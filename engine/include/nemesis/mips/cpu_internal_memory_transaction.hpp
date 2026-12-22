#pragma once

#include <cstdint>

namespace nemesis::mips {

// Internal RAM/scratchpad transaction lifecycle. This deliberately does not
// model DEVn_DELAY/COM_DELAY, own DMA arbitration, or advance the shared clock.
enum class CpuInternalMemoryRegion : std::uint8_t {
    none,
    main_ram,
    scratchpad
};

enum class CpuInternalMemoryPhase : std::uint8_t {
    idle,
    issued,
    waiting,
    granted,
    sampled,
    completed,
};

struct CpuInternalMemoryRequest final {
    std::uint32_t virtual_address{};
    std::uint8_t transfer_bytes{};
    CpuInternalMemoryRegion region{CpuInternalMemoryRegion::none};
};

struct CpuInternalMemoryState final {
    CpuInternalMemoryPhase phase{CpuInternalMemoryPhase::idle};
    CpuInternalMemoryRequest request{};
    std::uint32_t sampled_value{};
    bool sample_valid{};
    bool read_ordering_prepared{};
};

struct CpuInternalMemoryResult final {
    CpuInternalMemoryRequest request{};
    std::uint32_t value{};
};

[[nodiscard]] constexpr auto cpu_internal_memory_request_is_valid(
    const CpuInternalMemoryRequest& request) noexcept -> bool {
    return (request.region == CpuInternalMemoryRegion::main_ram ||
            request.region == CpuInternalMemoryRegion::scratchpad) &&
        (request.transfer_bytes == 1U || request.transfer_bytes == 2U ||
         request.transfer_bytes == 4U);
}

[[nodiscard]] constexpr auto cpu_internal_memory_state_is_coherent(
    const CpuInternalMemoryState& state) noexcept -> bool {
    if (state.phase == CpuInternalMemoryPhase::idle) {
        return state.request.virtual_address == 0U &&
            state.request.transfer_bytes == 0U &&
            state.request.region == CpuInternalMemoryRegion::none &&
            state.sampled_value == 0U && !state.sample_valid &&
            !state.read_ordering_prepared;
    }

    if (!cpu_internal_memory_request_is_valid(state.request)) return false;

    switch (state.phase) {
    case CpuInternalMemoryPhase::issued:
    case CpuInternalMemoryPhase::waiting:
    case CpuInternalMemoryPhase::granted:
        return state.sampled_value == 0U && !state.sample_valid;
    case CpuInternalMemoryPhase::sampled:
    case CpuInternalMemoryPhase::completed:
        return state.sample_valid;
    case CpuInternalMemoryPhase::idle:
        return false;
    }
    return false;
}

[[nodiscard]] constexpr auto begin_cpu_internal_memory_transaction(
    const CpuInternalMemoryRequest& request,
    CpuInternalMemoryState& state) noexcept -> bool {
    if (!cpu_internal_memory_state_is_coherent(state) ||
        state.phase != CpuInternalMemoryPhase::idle ||
        !cpu_internal_memory_request_is_valid(request))
        return false;
    CpuInternalMemoryState next{};
    next.phase = CpuInternalMemoryPhase::issued;
    next.request = request;
    state = next;
    return true;
}

[[nodiscard]] constexpr auto mark_cpu_internal_memory_waiting(
    CpuInternalMemoryState& state) noexcept -> bool {
    if (!cpu_internal_memory_state_is_coherent(state) ||
        state.phase != CpuInternalMemoryPhase::issued) return false;
    state.phase = CpuInternalMemoryPhase::waiting;
    return true;
}

// The existing DMA controller remains the sole grant authority. The caller
// may advance waiting -> granted only after its address-aware grant check.
[[nodiscard]] constexpr auto grant_cpu_internal_memory_transaction(
    CpuInternalMemoryState& state) noexcept -> bool {
    if (!cpu_internal_memory_state_is_coherent(state) ||
        (state.phase != CpuInternalMemoryPhase::issued &&
         state.phase != CpuInternalMemoryPhase::waiting))
        return false;
    state.phase = CpuInternalMemoryPhase::granted;
    return true;
}

using CpuInternalMemorySampleReader = bool (*)(
    void*, const CpuInternalMemoryRequest&, std::uint32_t&) noexcept;

// The callback is invoked at most once. On callback failure, the transaction
// remains granted and can be retried only if the reader contract guarantees
// that failure caused no observable memory/device side effect. For ordinary
// RAM/scratchpad reads that contract is straightforward; MMIO is out of scope.
[[nodiscard]] inline auto sample_cpu_internal_memory_transaction(
    void* context,
    CpuInternalMemorySampleReader reader,
    CpuInternalMemoryState& state) noexcept -> bool {
    if (reader == nullptr || !cpu_internal_memory_state_is_coherent(state) ||
        state.phase != CpuInternalMemoryPhase::granted || state.sample_valid)
        return false;
    std::uint32_t value = 0U;
    if (!reader(context, state.request, value)) return false;
    state.sampled_value = value;
    state.sample_valid = true;
    state.phase = CpuInternalMemoryPhase::sampled;
    return true;
}

[[nodiscard]] constexpr auto complete_cpu_internal_memory_transaction(
    CpuInternalMemoryState& state) noexcept -> bool {
    if (!cpu_internal_memory_state_is_coherent(state) ||
        state.phase != CpuInternalMemoryPhase::sampled || !state.sample_valid)
        return false;
    state.phase = CpuInternalMemoryPhase::completed;
    return true;
}

[[nodiscard]] constexpr auto consume_cpu_internal_memory_transaction(
    CpuInternalMemoryResult& output,
    CpuInternalMemoryState& state) noexcept -> bool {
    if (!cpu_internal_memory_state_is_coherent(state) ||
        state.phase != CpuInternalMemoryPhase::completed || !state.sample_valid)
        return false;
    output = {state.request, state.sampled_value};
    state = {};
    return true;
}

// Cancellation is safe only before sampling. Once sampled, the read value
// must be completed/consumed or superseded by an explicit architectural reset.
[[nodiscard]] constexpr auto cancel_unstarted_cpu_internal_memory_transaction(
    CpuInternalMemoryState& state) noexcept -> bool {
    if (!cpu_internal_memory_state_is_coherent(state) ||
        (state.phase != CpuInternalMemoryPhase::issued &&
         state.phase != CpuInternalMemoryPhase::waiting &&
         state.phase != CpuInternalMemoryPhase::granted))
        return false;
    if (state.sample_valid) return false;
    state = {};
    return true;
}

} // namespace nemesis::mips
