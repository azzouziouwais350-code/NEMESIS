#pragma once

#include <cstdint>

namespace nemesis::mips {

// Resumable CPU load-operation contract. This state preserves the decoded
// instruction identity and architectural merge context while the memory
// system services a load. It performs no bus access and advances no clocks.
enum class CpuMemoryOperationPhase : std::uint8_t {
    idle,
    issued,
    pending,
    completed,
    faulted
};

enum class CpuMemoryFault : std::uint8_t {
    none,
    address_error_load,
    bus_error,
    access_error
};

struct CpuMemoryLoadRequest final {
    std::uint32_t instruction_pc{};
    std::uint32_t instruction_word{};
    std::uint32_t virtual_address{};
    std::uint32_t destination_value_before{};
    std::uint8_t destination_register{};
    std::uint8_t transfer_bytes{};
    bool merges_destination{};
    // Dispatcher context needed to resume the same instruction without
    // reconstructing branch-delay or prior architectural load state.
    std::uint32_t next_pc{};
    std::uint32_t pending_load_value{};
    std::uint8_t pending_load_register{};
    bool in_delay_slot{};
    bool pending_load_valid{};
};

struct CpuMemoryLoadState final {
    CpuMemoryOperationPhase phase{CpuMemoryOperationPhase::idle};
    CpuMemoryLoadRequest request{};
    std::uint32_t result_value{};
    CpuMemoryFault fault{CpuMemoryFault::none};
};

struct CpuMemoryLoadResult final {
    std::uint32_t instruction_pc{};
    std::uint32_t instruction_word{};
    std::uint32_t virtual_address{};
    std::uint32_t value{};
    std::uint32_t destination_value_before{};
    std::uint8_t destination_register{};
    bool merges_destination{};
    std::uint32_t next_pc{};
    std::uint32_t pending_load_value{};
    std::uint8_t pending_load_register{};
    bool in_delay_slot{};
    bool pending_load_valid{};
};

// Issue captures the exact instruction and old destination value once. A
// zero destination is legal for loads: the memory access still has effects.
[[nodiscard]] constexpr auto begin_cpu_memory_load(
    const CpuMemoryLoadRequest& request,
    CpuMemoryLoadState& state) noexcept -> bool {
    if (state.phase != CpuMemoryOperationPhase::idle ||
        request.destination_register >= 32U ||
        request.pending_load_register >= 32U ||
        (request.pending_load_valid && request.pending_load_register == 0U) ||
        (request.transfer_bytes != 1U &&
         request.transfer_bytes != 2U &&
         request.transfer_bytes != 4U))
        return false;
    CpuMemoryLoadState next{};
    next.phase = CpuMemoryOperationPhase::issued;
    next.request = request;
    state = next;
    return true;
}

[[nodiscard]] constexpr auto mark_cpu_memory_load_pending(
    CpuMemoryLoadState& state) noexcept -> bool {
    if (state.phase != CpuMemoryOperationPhase::issued) return false;
    state.phase = CpuMemoryOperationPhase::pending;
    return true;
}

// The executor calls this exactly once after its qualified bus read has
// sampled data. The API deliberately receives the value; it never re-reads.
[[nodiscard]] constexpr auto complete_cpu_memory_load(
    std::uint32_t value,
    CpuMemoryLoadState& state) noexcept -> bool {
    if (state.phase != CpuMemoryOperationPhase::issued &&
        state.phase != CpuMemoryOperationPhase::pending)
        return false;
    state.result_value = value;
    state.phase = CpuMemoryOperationPhase::completed;
    return true;
}

[[nodiscard]] constexpr auto fault_cpu_memory_load(
    CpuMemoryFault fault,
    CpuMemoryLoadState& state) noexcept -> bool {
    if ((state.phase != CpuMemoryOperationPhase::issued &&
         state.phase != CpuMemoryOperationPhase::pending) ||
        fault == CpuMemoryFault::none)
        return false;
    state.fault = fault;
    state.phase = CpuMemoryOperationPhase::faulted;
    return true;
}

[[nodiscard]] constexpr auto consume_cpu_memory_load(
    CpuMemoryLoadState& state,
    CpuMemoryLoadResult& output) noexcept -> bool {
    if (state.phase != CpuMemoryOperationPhase::completed) return false;
    const CpuMemoryLoadResult result{
        state.request.instruction_pc,
        state.request.instruction_word,
        state.request.virtual_address,
        state.result_value,
        state.request.destination_value_before,
        state.request.destination_register,
        state.request.merges_destination,
        state.request.next_pc,
        state.request.pending_load_value,
        state.request.pending_load_register,
        state.request.in_delay_slot,
        state.request.pending_load_valid
    };
    output = result;
    state = {};
    return true;
}

[[nodiscard]] constexpr auto consume_cpu_memory_load_fault(
    CpuMemoryLoadState& state,
    CpuMemoryFault& output) noexcept -> bool {
    if (state.phase != CpuMemoryOperationPhase::faulted ||
        state.fault == CpuMemoryFault::none)
        return false;
    output = state.fault;
    state = {};
    return true;
}

// Discarding this CPU-side continuation never reverses a bus/MMIO side effect
// that has already occurred. The caller must not retry a sampled operation.
[[nodiscard]] constexpr auto cancel_cpu_memory_load(
    CpuMemoryLoadState& state) noexcept -> bool {
    // A completed load has already captured its bus value. Retain it until
    // architectural consumption or an explicit CPU reset; cancellation must
    // not make the caller believe that repeating the read is safe.
    if (state.phase == CpuMemoryOperationPhase::idle ||
        state.phase == CpuMemoryOperationPhase::completed)
        return false;
    state = {};
    return true;
}

} // namespace nemesis::mips
