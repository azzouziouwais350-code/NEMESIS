#pragma once

#include <cstdint>

namespace nemesis::mips {

// Pure, resumable progress tracker for one W-buffer entry.
//
// This class deliberately knows nothing about the CPU clock, RAM, DMA
// controller, or queue ownership. The caller supplies one bus-grant decision
// per attempted transfer cycle and performs the RAM commit only after
// commit_ready. The tracker does not itself drive or suspend interpreter execution.
enum class CpuWriteFlushProgressState : std::uint8_t {
    idle,
    waiting_for_bus,
    transferring,
    commit_ready,
    complete
};

enum class CpuWriteFlushAdvanceResult : std::uint8_t {
    no_request,
    waiting_for_bus,
    cycle_consumed,
    commit_ready
};

class CpuWriteFlushProgress final {
public:
    [[nodiscard]] constexpr auto state() const noexcept
        -> CpuWriteFlushProgressState {
        return state_;
    }

    [[nodiscard]] constexpr auto remaining_cycles() const noexcept
        -> std::uint32_t {
        return remaining_cycles_;
    }

    [[nodiscard]] constexpr auto active_address() const noexcept
        -> std::uint32_t {
        return address_;
    }

    // Starts tracking one entry. A zero-cycle transfer is rejected because
    // the source profiles describe positive transfer costs.
    [[nodiscard]] constexpr auto request(
        std::uint32_t canonical_physical_address,
        std::uint32_t transfer_cycles) noexcept -> bool {
        if ((state_ != CpuWriteFlushProgressState::idle &&
             state_ != CpuWriteFlushProgressState::complete) ||
            transfer_cycles == 0U)
            return false;

        address_ = canonical_physical_address & ~3U;
        remaining_cycles_ = transfer_cycles;
        state_ = CpuWriteFlushProgressState::waiting_for_bus;
        return true;
    }

    // A denied bus grant consumes no transfer time. Each granted call
    // consumes exactly one caller-accounted transfer cycle.
    [[nodiscard]] constexpr auto advance_cycle(
        bool cpu_bus_granted) noexcept -> CpuWriteFlushAdvanceResult {
        if (state_ == CpuWriteFlushProgressState::idle ||
            state_ == CpuWriteFlushProgressState::complete)
            return CpuWriteFlushAdvanceResult::no_request;
        if (state_ == CpuWriteFlushProgressState::commit_ready)
            return CpuWriteFlushAdvanceResult::commit_ready;
        if (!cpu_bus_granted) {
            state_ = CpuWriteFlushProgressState::waiting_for_bus;
            return CpuWriteFlushAdvanceResult::waiting_for_bus;
        }

        --remaining_cycles_;
        if (remaining_cycles_ == 0U) {
            state_ = CpuWriteFlushProgressState::commit_ready;
            return CpuWriteFlushAdvanceResult::commit_ready;
        }

        state_ = CpuWriteFlushProgressState::transferring;
        return CpuWriteFlushAdvanceResult::cycle_consumed;
    }

    // The owner commits the queue entry to RAM, then acknowledges it here.
    // Repeated acknowledgements fail, preventing duplicate logical commits.
    [[nodiscard]] constexpr auto mark_committed() noexcept -> bool {
        if (state_ != CpuWriteFlushProgressState::commit_ready)
            return false;
        state_ = CpuWriteFlushProgressState::complete;
        return true;
    }

private:
    CpuWriteFlushProgressState state_{CpuWriteFlushProgressState::idle};
    std::uint32_t address_{};
    std::uint32_t remaining_cycles_{};
};

} // namespace nemesis::mips
