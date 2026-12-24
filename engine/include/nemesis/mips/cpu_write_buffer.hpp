#pragma once

#include <nemesis/mips/cpu_shared_clock_scheduler.hpp>
#include <nemesis/mips/cpu_write_flush_progress.hpp>
#include <nemesis/mips/cpu_state.hpp>
#include <nemesis/mips/exception.hpp>
#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// Owns the existing CPU W-buffer retirement policy used before CPU reads.
// The queue itself remains architectural CPU state; this adapter supplies
// real bus arbitration, RAM retirement, shared-clock progression and IRQ sync.
class CpuWriteBuffer final {
public:
    CpuWriteBuffer(
        PsxBus& bus, CpuState& state,
        CpuSharedClockScheduler& scheduler) noexcept
        : bus_(bus), state_(state), scheduler_(scheduler) {}

    [[nodiscard]] auto prepare_read_ordering(
        std::uint32_t address) noexcept -> MemoryAccess {
        return is_kseg1_address(address)
            ? drain_all() : drain_through(address);
    }

    [[nodiscard]] auto retire_one() noexcept -> MemoryAccess {
        const auto* pending = state_.write_queue().front();
        if (pending == nullptr) return MemoryAccess::success;

        // The current interpreter model charges one granted retirement slot.
        // Progress lives in CpuState so adapter recreation cannot discard an
        // in-flight entry. Source-specific multi-cycle profiles remain diagnostic.
        auto& progress = state_.cpu_write_flush_progress();
        const auto progress_state = progress.state();
        if (progress_state == CpuWriteFlushProgressState::idle ||
            progress_state == CpuWriteFlushProgressState::complete) {
            if (!progress.request(pending->address, 1U))
                return MemoryAccess::unmapped;
        } else if (progress.active_address() != pending->address) {
            // Never apply a retained transfer to a different FIFO head.
            return MemoryAccess::unmapped;
        }

        while (!clock_failed_ &&
               progress.state() == CpuWriteFlushProgressState::waiting_for_bus &&
               !bus_.cpu_bus_available_for(progress.active_address(), false)) {
            advance_shared_cycle();
            if (clock_failed_) return MemoryAccess::unmapped;
            if (progress.advance_cycle(false) !=
                CpuWriteFlushAdvanceResult::waiting_for_bus)
                return MemoryAccess::unmapped;
        }
        if (clock_failed_) return MemoryAccess::unmapped;

        // A ready state means RAM was already committed by this operation.
        // Otherwise preserve the established visibility boundary: commit RAM
        // first, then charge the granted transfer slot.
        if (progress.state() != CpuWriteFlushProgressState::commit_ready) {
            const auto result = bus_.retire_cpu_write(*pending);
            if (result != MemoryAccess::success) return result;
            if (progress.advance_cycle(true) !=
                CpuWriteFlushAdvanceResult::commit_ready)
                return MemoryAccess::unmapped;
        }

        CpuWriteQueueEntry retired{};
        if (!state_.write_queue().pop(retired) || !progress.mark_committed())
            return MemoryAccess::unmapped;

        // Queue retirement and its one-cycle charge remain in their original
        // order. A scheduler failure is reported after the already-visible
        // RAM commit, matching the previous adapter's failure boundary.
        advance_shared_cycle();
        return clock_failed_ ? MemoryAccess::unmapped : MemoryAccess::success;
    }

    [[nodiscard]] auto drain_all() noexcept -> MemoryAccess {
        while (!state_.write_queue().empty()) {
            const auto result = retire_one();
            if (result != MemoryAccess::success) return result;
        }
        return MemoryAccess::success;
    }

    [[nodiscard]] auto drain_through(std::uint32_t address) noexcept
        -> MemoryAccess {
        const auto count = state_.write_queue().entries_through_64_byte_region(
            canonical_ram_address(address));
        for (std::size_t index = 0U; index < count; ++index) {
            const auto result = retire_one();
            if (result != MemoryAccess::success) return result;
        }
        return MemoryAccess::success;
    }

    [[nodiscard]] auto clock_failed() const noexcept -> bool {
        return clock_failed_;
    }

private:
    [[nodiscard]] static auto is_kseg1_address(
        std::uint32_t address) noexcept -> bool {
        return address >= 0xA0000000U && address <= 0xBFFFFFFFU;
    }

    [[nodiscard]] static auto physical_address(
        std::uint32_t address) noexcept -> std::uint32_t {
        return address >= 0x80000000U && address <= 0xBFFFFFFFU
            ? address & 0x1FFFFFFFU : address;
    }

    [[nodiscard]] static auto canonical_ram_address(
        std::uint32_t address) noexcept -> std::uint32_t {
        const auto physical = physical_address(address);
        return GuestMemory::is_main_ram_address(address)
            ? physical & 0x001FFFFFU : physical;
    }

    auto synchronize_interrupt_line() noexcept -> void {
        auto cause = state_.read_cop0(cop0_cause);
        if (bus_.interrupts().pending()) cause |= (1U << 10U);
        else cause &= ~(1U << 10U);
        state_.write_cop0(cop0_cause, cause);
    }

    auto advance_shared_cycle() noexcept -> void {
        if (!scheduler_.advance_cycles(
                bus_, state_, 1U,
                [this]() noexcept { synchronize_interrupt_line(); }))
            clock_failed_ = true;
    }

    PsxBus& bus_;
    CpuState& state_;
    CpuSharedClockScheduler& scheduler_;
    bool clock_failed_{};
};

} // namespace nemesis::mips
