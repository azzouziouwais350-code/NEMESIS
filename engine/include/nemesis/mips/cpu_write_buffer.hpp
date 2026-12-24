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

// Result of one bounded W-buffer retirement attempt. waiting_for_bus means
// exactly one shared clock slot was advanced and the FIFO head is unchanged.
enum class CpuWriteFlushStepResult : std::uint8_t {
    empty,
    waiting_for_bus,
    committed,
    failed
};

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

    // Advance at most one denied-bus wait slot or one granted transfer
    // slot. The CPU-owned progress record survives this call, allowing a
    // future instruction executor to yield between attempts.
    [[nodiscard]] auto advance_retirement() noexcept
        -> CpuWriteFlushStepResult {
        const auto* pending = state_.write_queue().front();
        if (pending == nullptr) return CpuWriteFlushStepResult::empty;

        auto& progress = state_.cpu_write_flush_progress();
        const auto progress_state = progress.state();
        if (progress_state == CpuWriteFlushProgressState::idle ||
            progress_state == CpuWriteFlushProgressState::complete) {
            if (!progress.request(pending->address, 1U))
                return CpuWriteFlushStepResult::failed;
        } else if (progress.active_address() != pending->address) {
            return CpuWriteFlushStepResult::failed;
        }

        if (progress.state() == CpuWriteFlushProgressState::waiting_for_bus ||
            progress.state() == CpuWriteFlushProgressState::transferring) {
            if (!bus_.cpu_bus_available_for(progress.active_address(), false)) {
                advance_shared_cycle();
                if (clock_failed_) return CpuWriteFlushStepResult::failed;
                return progress.advance_cycle(false) ==
                    CpuWriteFlushAdvanceResult::waiting_for_bus
                    ? CpuWriteFlushStepResult::waiting_for_bus
                    : CpuWriteFlushStepResult::failed;
            }

            const auto advanced = progress.advance_cycle(true);
            if (advanced == CpuWriteFlushAdvanceResult::cycle_consumed) {
                advance_shared_cycle();
                return clock_failed_ ? CpuWriteFlushStepResult::failed
                                     : CpuWriteFlushStepResult::waiting_for_bus;
            }
            if (advanced != CpuWriteFlushAdvanceResult::commit_ready)
                return CpuWriteFlushStepResult::failed;
        }

        if (progress.state() != CpuWriteFlushProgressState::commit_ready)
            return CpuWriteFlushStepResult::failed;

        // Commit only after the progress state reaches commit_ready. If RAM
        // rejects the write, the FIFO head and progress record remain intact
        // so the same entry can be retried without advancing the clock twice.
        const auto commit_result = bus_.retire_cpu_write(*pending);
        if (commit_result != MemoryAccess::success)
            return CpuWriteFlushStepResult::failed;

        CpuWriteQueueEntry retired{};
        if (!state_.write_queue().pop(retired) || !progress.mark_committed())
            return CpuWriteFlushStepResult::failed;

        // If this is the store currently suspended in the CPU, acknowledge
        // only its exact queue identity. Older FIFO entries may retire first
        // and must not advance the continuation belonging to a later store.
        auto& store_continuation = state_.cpu_store_continuation();
        if (store_continuation.phase == CpuStoreContinuationPhase::enqueued &&
            store_continuation.queue_entry_id == retired.entry_id &&
            !mark_cpu_store_continuation_retired(
                retired.entry_id, store_continuation))
            return CpuWriteFlushStepResult::failed;

        // Keep the legacy order: RAM commit and FIFO retirement precede the
        // final shared-clock advancement.
        advance_shared_cycle();
        return clock_failed_ ? CpuWriteFlushStepResult::failed
                             : CpuWriteFlushStepResult::committed;
    }

    [[nodiscard]] auto retire_one() noexcept -> MemoryAccess {
        for (;;) {
            const auto result = advance_retirement();
            if (result == CpuWriteFlushStepResult::waiting_for_bus) continue;
            if (result == CpuWriteFlushStepResult::empty ||
                result == CpuWriteFlushStepResult::committed)
                return MemoryAccess::success;
            return MemoryAccess::unmapped;
        }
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
