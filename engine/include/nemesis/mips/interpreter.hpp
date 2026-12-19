#pragma once

#include <nemesis/mips/cpu_state.hpp>
#include <nemesis/mips/instruction.hpp>

namespace nemesis::mips {

enum class StepResult : unsigned char {
    executed,
    unsupported_instruction,
    control_transfer_in_delay_slot,
    arithmetic_overflow,
    reserved_instruction,
    address_error,
    unmapped_memory
};

// Executes one already-fetched instruction. Instruction fetch, memory access,
// load-delay behavior, exceptions, interrupts and COP0 are not implemented yet.
[[nodiscard]] auto execute_instruction(
    CpuState& state,
    const DecodedInstruction& instruction) noexcept -> StepResult;

class GuestMemory;
[[nodiscard]] auto execute_instruction(
    CpuState& state,
    const DecodedInstruction& instruction,
    GuestMemory& memory) noexcept -> StepResult;

} // namespace nemesis::mips
