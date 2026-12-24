#pragma once

#include <nemesis/mips/cpu_write_flush_progress.hpp>

namespace nemesis::mips {

enum class CpuWriteFlushCycleResult : unsigned char {
    no_request,
    waiting_for_bus,
    cycle_consumed,
    commit_ready,
    scheduler_failed
};

// Advances exactly one shared CPU clock for an active W-buffer flush attempt.
// A denied grant still advances peripherals/HI-LO/IRQ once, but does not reduce
// the entry's remaining transfer cycles. This helper does not commit RAM or
// dequeue the entry; the owner must do so after commit_ready.
template <typename Bus, typename Cpu, typename Scheduler,
          typename InterruptSync>
[[nodiscard]] auto advance_cpu_write_flush_cycle(
    CpuWriteFlushProgress& progress, Bus& bus, Cpu& cpu,
    Scheduler& scheduler, InterruptSync&& synchronize_interrupts) noexcept
    -> CpuWriteFlushCycleResult {
    const auto state = progress.state();
    if (state == CpuWriteFlushProgressState::idle ||
        state == CpuWriteFlushProgressState::complete)
        return CpuWriteFlushCycleResult::no_request;

    if (state == CpuWriteFlushProgressState::commit_ready)
        return CpuWriteFlushCycleResult::commit_ready;

    const bool granted =
        bus.cpu_bus_available_for(progress.active_address(), false);

    // Every attempted transfer slot advances the shared clock exactly once,
    // whether DMA grants the CPU the bus or keeps ownership.
    if (!scheduler.advance_cycles(
            bus, cpu, 1U,
            static_cast<InterruptSync&&>(synchronize_interrupts)))
        return CpuWriteFlushCycleResult::scheduler_failed;

    const auto advanced = progress.advance_cycle(granted);
    switch (advanced) {
    case CpuWriteFlushAdvanceResult::no_request:
        return CpuWriteFlushCycleResult::no_request;
    case CpuWriteFlushAdvanceResult::waiting_for_bus:
        return CpuWriteFlushCycleResult::waiting_for_bus;
    case CpuWriteFlushAdvanceResult::cycle_consumed:
        return CpuWriteFlushCycleResult::cycle_consumed;
    case CpuWriteFlushAdvanceResult::commit_ready:
        return CpuWriteFlushCycleResult::commit_ready;
    }
    return CpuWriteFlushCycleResult::scheduler_failed;
}

} // namespace nemesis::mips
