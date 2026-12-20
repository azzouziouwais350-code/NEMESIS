#pragma once

#include <nemesis/mips/cpu_memory_operation.hpp>
#include <nemesis/mips/cpu_state.hpp>
#include <nemesis/mips/instruction.hpp>

#include <cstdint>

namespace nemesis::mips {

enum class CpuMemoryLoadPreflight : std::uint8_t {
    ready,
    not_load,
    address_error
};

// Captures every architectural input needed to suspend a decoded load.
// This is a pure preflight: it performs no memory access, state mutation,
// bus request, or clock advancement. Output is unchanged on failure.
[[nodiscard]] inline auto prepare_cpu_memory_load(
    const CpuState& cpu,
    const DecodedInstruction& instruction,
    CpuMemoryLoadRequest& output) noexcept -> CpuMemoryLoadPreflight {
    if (!is_load_operation(instruction.operation))
        return CpuMemoryLoadPreflight::not_load;

    const auto address = cpu.read_gpr(instruction.rs) +
        static_cast<std::uint32_t>(instruction.immediate);
    std::uint8_t transfer_bytes = 4U;
    switch (instruction.operation) {
    case Operation::lb:
    case Operation::lbu:
        transfer_bytes = 1U;
        break;
    case Operation::lh:
    case Operation::lhu:
        transfer_bytes = 2U;
        if ((address & 1U) != 0U)
            return CpuMemoryLoadPreflight::address_error;
        break;
    case Operation::lw:
        if ((address & 3U) != 0U)
            return CpuMemoryLoadPreflight::address_error;
        break;
    case Operation::lwl:
    case Operation::lwr:
        break;
    default:
        return CpuMemoryLoadPreflight::not_load;
    }

    CpuMemoryLoadRequest request{};
    request.instruction_pc = cpu.pc();
    request.instruction_word = instruction.raw;
    request.virtual_address = address;
    request.destination_value_before = cpu.read_gpr(instruction.rt);
    request.destination_register = instruction.rt;
    request.transfer_bytes = transfer_bytes;
    request.merges_destination =
        instruction.operation == Operation::lwl ||
        instruction.operation == Operation::lwr;
    request.next_pc = cpu.next_pc();
    request.pending_load_value = cpu.pending_load_value();
    request.pending_load_register = cpu.pending_load_register();
    request.in_delay_slot = cpu.in_delay_slot();
    request.pending_load_valid = cpu.has_pending_load();
    output = request;
    return CpuMemoryLoadPreflight::ready;
}

} // namespace nemesis::mips
