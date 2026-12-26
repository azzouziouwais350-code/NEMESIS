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
    unmapped_memory,
    syscall_exception,
    breakpoint_exception,
    coprocessor_unusable,
    coprocessor_unusable_2,
    exception_taken,
    // A bus-backed RAM load or a store blocked by a full W-buffer is
    // suspended; call step_instruction again with the same CPU and bus to resume.
    waiting,
    // A sampled load could not retire because the live CPU state no longer
    // matches its captured instruction snapshot. Restore that state and retry,
    // or reset the CPU; the retained sample must not be replayed.
    continuation_conflict
};

// Executes one already-fetched instruction. This overload has no guest bus;
// memory instructions report unsupported. Exceptions are entered by step_instruction.
[[nodiscard]] auto execute_instruction(
    CpuState& state,
    const DecodedInstruction& instruction) noexcept -> StepResult;

class GuestMemory;
class PsxBus;
[[nodiscard]] auto step_instruction(CpuState& state, GuestMemory& memory) noexcept
    -> StepResult;
[[nodiscard]] auto execute_instruction(
    CpuState& state,
    const DecodedInstruction& instruction,
    GuestMemory& memory) noexcept -> StepResult;
[[nodiscard]] auto step_instruction(CpuState& state, PsxBus& bus) noexcept
    -> StepResult;

[[nodiscard]] auto execute_instruction(
    CpuState& state,
    const DecodedInstruction& instruction,
    PsxBus& bus) noexcept -> StepResult;

} // namespace nemesis::mips
