#pragma once

#include <nemesis/mips/instruction.hpp>

#include <cstdint>

namespace nemesis::mips {

// Captured instruction context for a future resumable execution path.
// This is data-only: it does not fetch, execute, access memory, or advance time.
enum class CpuInstructionContinuationPhase : std::uint8_t {
    idle,
    captured,
    suspended,
    ready_to_resume
};

struct CpuInstructionContinuationEffects final {
    bool gpr_write_valid{};
    std::uint8_t gpr_destination{};
    std::uint32_t gpr_value{};
    bool pc_update_valid{};
    std::uint32_t pc_value{};
    std::uint32_t next_pc_value{};
    bool delay_slot_after{};
};

struct CpuInstructionContinuation final {
    CpuInstructionContinuationPhase phase{CpuInstructionContinuationPhase::idle};
    DecodedInstruction instruction{};
    std::uint32_t instruction_pc{};
    std::uint32_t next_pc{};
    std::uint32_t rs_value{};
    std::uint32_t rt_value{};
    std::uint32_t effective_address{};
    std::uint32_t destination_value_before{};
    std::uint32_t sampled_value{};
    std::uint32_t result_value{};
    std::uint8_t destination_register{};
    bool in_delay_slot{};
    bool effective_address_valid{};
    bool sample_valid{};
    bool result_valid{};
    CpuInstructionContinuationEffects effects{};
};

[[nodiscard]] constexpr auto capture_cpu_instruction_continuation(
    const DecodedInstruction& instruction,
    std::uint32_t instruction_pc,
    std::uint32_t next_pc,
    bool in_delay_slot,
    std::uint32_t rs_value,
    std::uint32_t rt_value,
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::idle ||
        !instruction.supported())
        return false;
    CpuInstructionContinuation next{};
    next.phase = CpuInstructionContinuationPhase::captured;
    next.instruction = instruction;
    next.instruction_pc = instruction_pc;
    next.next_pc = next_pc;
    next.in_delay_slot = in_delay_slot;
    next.rs_value = rs_value;
    next.rt_value = rt_value;
    next.destination_register = is_load_operation(instruction.operation)
        ? instruction.rt : 0U;
    next.destination_value_before = rt_value;
    state = next;
    return true;
}

[[nodiscard]] constexpr auto suspend_cpu_instruction_continuation(
    CpuInstructionContinuation& state,
    std::uint32_t effective_address) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::captured ||
        !is_memory_access_operation(state.instruction.operation))
        return false;
    state.effective_address = effective_address;
    state.effective_address_valid = true;
    state.phase = CpuInstructionContinuationPhase::suspended;
    return true;
}

[[nodiscard]] constexpr auto sample_cpu_instruction_continuation(
    std::uint32_t sampled_value,
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::suspended ||
        !is_load_operation(state.instruction.operation) ||
        !state.effective_address_valid || state.sample_valid)
        return false;
    state.sampled_value = sampled_value;
    state.sample_valid = true;
    return true;
}

[[nodiscard]] constexpr auto prepare_cpu_instruction_resume(
    std::uint32_t result_value,
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::suspended ||
        !state.effective_address_valid ||
        (is_load_operation(state.instruction.operation) && !state.sample_valid))
        return false;
    state.result_value = result_value;
    state.result_valid = true;
    state.phase = CpuInstructionContinuationPhase::ready_to_resume;
    return true;
}

// Stage, but do not publish, a single architectural GPR write.
[[nodiscard]] constexpr auto stage_cpu_instruction_gpr_write(
    std::uint8_t destination,
    std::uint32_t value,
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::ready_to_resume ||
        !state.result_valid || destination == 0U || destination >= 32U ||
        state.effects.gpr_write_valid ||
        !writes_gpr(state.instruction, destination) ||
        (is_load_operation(state.instruction.operation) &&
            (destination != state.destination_register ||
             value != state.result_value)))
        return false;
    state.effects.gpr_write_valid = true;
    state.effects.gpr_destination = destination;
    state.effects.gpr_value = value;
    return true;
}

// Stage PC and delay-slot metadata explicitly; never infer either at commit.
[[nodiscard]] constexpr auto stage_cpu_instruction_pc_update(
    std::uint32_t pc,
    std::uint32_t next_pc,
    bool delay_slot_after,
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::ready_to_resume ||
        !state.result_valid || state.effects.pc_update_valid)
        return false;
    state.effects.pc_update_valid = true;
    state.effects.pc_value = pc;
    state.effects.next_pc_value = next_pc;
    state.effects.delay_slot_after = delay_slot_after;
    return true;
}

// Transfers the complete staged effect record once, then retires the context.
// The caller applies the record; this helper does not mutate CpuState registers.
[[nodiscard]] constexpr auto take_cpu_instruction_continuation_effects(
    CpuInstructionContinuationEffects& output,
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::ready_to_resume ||
        !state.result_valid || !state.effects.pc_update_valid)
        return false;
    if (gpr_write_mask(state.instruction) != 0U &&
        !state.effects.gpr_write_valid)
        return false;
    output = state.effects;
    state = {};
    return true;
}

[[nodiscard]] constexpr auto consume_cpu_instruction_continuation(
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::ready_to_resume ||
        !state.result_valid)
        return false;
    state = {};
    return true;
}

[[nodiscard]] constexpr auto cancel_cpu_instruction_continuation(
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase == CpuInstructionContinuationPhase::idle) return false;
    state = {};
    return true;
}

} // namespace nemesis::mips
