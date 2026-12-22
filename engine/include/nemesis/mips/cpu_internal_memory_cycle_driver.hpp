#pragma once

#include <nemesis/mips/cpu_internal_memory_transaction.hpp>
#include <nemesis/mips/cpu_shared_clock_scheduler.hpp>
#include <nemesis/mips/guest_memory.hpp>

#include <cstdint>

namespace nemesis::mips {

enum class CpuInternalMemoryStepResult : std::uint8_t {
    waiting,
    completed,
    invalid_request,
    preparation_failed,
    sample_failed,
    clock_failed
};

using CpuInternalMemoryGrantCheck = bool (*)(void*, std::uint32_t) noexcept;
using CpuInternalMemoryReadPrepare = bool (*)(
    void*, const CpuInternalMemoryRequest&) noexcept;

// Validate every byte against the same GuestMemory mapping. This rejects
// cross-region accesses and, importantly, KSEG1 scratchpad aliases.
[[nodiscard]] inline auto cpu_internal_memory_request_matches_mapping(
    const CpuInternalMemoryRequest& request) noexcept -> bool {
    if (!cpu_internal_memory_request_is_valid(request)) return false;

    const auto first = static_cast<std::uint64_t>(request.virtual_address);
    for (std::uint8_t byte = 0U; byte < request.transfer_bytes; ++byte) {
        const auto address = first + byte;
        if (address > 0xFFFFFFFFULL) return false;
        const auto current = static_cast<std::uint32_t>(address);
        if (request.region == CpuInternalMemoryRegion::main_ram) {
            if (!GuestMemory::is_main_ram_address(current)) return false;
        } else if (request.region == CpuInternalMemoryRegion::scratchpad) {
            if (!GuestMemory::is_scratchpad_address(current)) return false;
        } else {
            return false;
        }
    }
    return true;
}

// Advance one resumable transaction step. A blocked RAM request advances
// exactly one shared cycle and returns; the next call re-queries the existing
// DMA grant policy. Scratchpad bypasses external DMA only after mapping
// validation. The driver never owns arbitration or performs memory access
// itself; both policies are supplied by the existing bus-facing caller.
template <typename Bus, typename Cpu, typename Scheduler, typename InterruptSync>
[[nodiscard]] inline auto step_cpu_internal_memory_transaction(
    void* context,
    CpuInternalMemoryGrantCheck grant_check,
    CpuInternalMemoryReadPrepare prepare_read,
    CpuInternalMemorySampleReader reader,
    CpuInternalMemoryState& state,
    Bus& bus,
    Cpu& cpu,
    Scheduler& scheduler,
    InterruptSync&& synchronize_interrupts) noexcept
    -> CpuInternalMemoryStepResult {
    const auto phase = state.phase;
    if (!cpu_internal_memory_state_is_coherent(state) ||
        (phase != CpuInternalMemoryPhase::issued &&
         phase != CpuInternalMemoryPhase::waiting &&
         phase != CpuInternalMemoryPhase::granted) ||
        !cpu_internal_memory_request_matches_mapping(state.request) ||
        reader == nullptr)
        return CpuInternalMemoryStepResult::invalid_request;

    // W-buffer ordering is a separate, once-per-transaction preparation step.
    // The callback may make partial FIFO progress before reporting failure, so
    // it must be safe to retry by draining whatever remains.
    if (!state.read_ordering_prepared) {
        if (prepare_read == nullptr)
            return CpuInternalMemoryStepResult::invalid_request;
        if (!prepare_read(context, state.request))
            return CpuInternalMemoryStepResult::preparation_failed;
        state.read_ordering_prepared = true;
    }

    if (phase != CpuInternalMemoryPhase::granted) {
        if (state.request.region == CpuInternalMemoryRegion::main_ram) {
            if (grant_check == nullptr)
                return CpuInternalMemoryStepResult::invalid_request;
            if (!grant_check(context, state.request.virtual_address)) {
                if (phase == CpuInternalMemoryPhase::issued &&
                    !mark_cpu_internal_memory_waiting(state))
                    return CpuInternalMemoryStepResult::invalid_request;
                if (!scheduler.advance_cycles(
                        bus, cpu, 1U, synchronize_interrupts))
                    return CpuInternalMemoryStepResult::clock_failed;
                return CpuInternalMemoryStepResult::waiting;
            }
        }

        if (!grant_cpu_internal_memory_transaction(state))
            return CpuInternalMemoryStepResult::invalid_request;
    }

    if (!sample_cpu_internal_memory_transaction(
            context, reader, state))
        return CpuInternalMemoryStepResult::sample_failed;
    if (!complete_cpu_internal_memory_transaction(state))
        return CpuInternalMemoryStepResult::invalid_request;
    return CpuInternalMemoryStepResult::completed;
}

} // namespace nemesis::mips
