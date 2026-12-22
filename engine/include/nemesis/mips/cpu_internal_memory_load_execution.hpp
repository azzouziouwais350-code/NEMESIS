#pragma once

#include <nemesis/mips/cpu_instruction_continuation.hpp>
#include <nemesis/mips/cpu_internal_memory_cycle_driver.hpp>
#include <nemesis/mips/cpu_memory_load_transform.hpp>
#include <nemesis/mips/cpu_memory_operation.hpp>
#include <nemesis/mips/cpu_state.hpp>

#include <cstdint>

namespace nemesis::mips {

// Data-only owner for a RAM/scratchpad load that may outlive one interpreter
// step. The memory transaction and architectural instruction continuation
// remain correlated until the caller consumes and retires the staged result.
struct CpuInternalMemoryLoadExecutionState final {
    CpuInstructionContinuation instruction{};
    CpuMemoryLoadRequest architectural_request{};
    CpuInternalMemoryState memory{};
    bool result_consumed{};
};

struct CpuInternalMemoryLoadExecutionRequest final {
    DecodedInstruction instruction{};
    std::uint32_t instruction_pc{};
    std::uint32_t next_pc{};
    bool in_delay_slot{};
    std::uint32_t rs_value{};
    std::uint32_t rt_value{};
    CpuMemoryLoadRequest architectural{};
    CpuInternalMemoryRequest internal{};
};

struct CpuInternalMemoryLoadExecutionResult final {
    std::uint32_t instruction_pc{};
    std::uint32_t instruction_word{};
    std::uint32_t effective_address{};
    std::uint32_t sampled_value{};
    std::uint32_t result_value{};
    std::uint32_t next_pc{};
    std::uint32_t pending_load_value{};
    std::uint8_t destination_register{};
    std::uint8_t pending_load_register{};
    bool in_delay_slot{};
    bool pending_load_valid{};
};

[[nodiscard]] constexpr auto cpu_internal_memory_load_width(
    Operation operation) noexcept -> std::uint8_t {
    switch (operation) {
    case Operation::lb:
    case Operation::lbu: return 1U;
    case Operation::lh:
    case Operation::lhu: return 2U;
    case Operation::lwl:
    case Operation::lw:
    case Operation::lwr: return 4U;
    default: return 0U;
    }
}

[[nodiscard]] constexpr auto cpu_internal_memory_load_execution_is_coherent(
    const CpuInternalMemoryLoadExecutionState& state) noexcept -> bool {
    const auto& instruction = state.instruction;
    const auto& architectural = state.architectural_request;
    const auto& memory = state.memory;

    if (instruction.phase == CpuInstructionContinuationPhase::idle ||
        !instruction.instruction.supported() ||
        !is_load_operation(instruction.instruction.operation) ||
        instruction.instruction.raw != architectural.instruction_word ||
        instruction.instruction_pc != architectural.instruction_pc ||
        instruction.next_pc != architectural.next_pc ||
        instruction.in_delay_slot != architectural.in_delay_slot ||
        !instruction.effective_address_valid ||
        instruction.effective_address != architectural.virtual_address ||
        instruction.destination_register != architectural.destination_register ||
        instruction.destination_value_before !=
            architectural.destination_value_before ||
        instruction.instruction.rt != architectural.destination_register ||
        architectural.transfer_bytes !=
            cpu_internal_memory_load_width(instruction.instruction.operation) ||
        architectural.merges_destination !=
            (instruction.instruction.operation == Operation::lwl ||
             instruction.instruction.operation == Operation::lwr) ||
        architectural.pending_load_register >= 32U ||
        (architectural.pending_load_valid &&
            architectural.pending_load_register == 0U))
        return false;

    if (state.result_consumed) {
        return instruction.phase ==
                CpuInstructionContinuationPhase::ready_to_resume &&
            instruction.result_valid && instruction.sample_valid &&
            memory.phase == CpuInternalMemoryPhase::idle;
    }

    const auto expected_internal_address =
        instruction.instruction.operation == Operation::lwl ||
        instruction.instruction.operation == Operation::lwr
            ? instruction.effective_address & ~3U
            : instruction.effective_address;
    if (memory.request.virtual_address != expected_internal_address ||
        memory.request.transfer_bytes != architectural.transfer_bytes ||
        !cpu_internal_memory_request_matches_mapping(memory.request))
        return false;

    const bool waiting = instruction.phase ==
            CpuInstructionContinuationPhase::suspended &&
        !instruction.sample_valid && !instruction.result_valid &&
        (memory.phase == CpuInternalMemoryPhase::issued ||
         memory.phase == CpuInternalMemoryPhase::waiting ||
         memory.phase == CpuInternalMemoryPhase::granted);

    const bool sampled = instruction.phase ==
            CpuInstructionContinuationPhase::suspended &&
        instruction.sample_valid && !instruction.result_valid &&
        memory.phase == CpuInternalMemoryPhase::completed &&
        memory.sample_valid &&
        instruction.sampled_value == memory.sampled_value;

    const bool ready = instruction.phase ==
            CpuInstructionContinuationPhase::ready_to_resume &&
        instruction.sample_valid && instruction.result_valid &&
        memory.phase == CpuInternalMemoryPhase::completed &&
        memory.sample_valid &&
        instruction.sampled_value == memory.sampled_value;

    return waiting || sampled || ready;
}

[[nodiscard]] constexpr auto begin_cpu_internal_memory_load_execution(
    const CpuInternalMemoryLoadExecutionRequest& request,
    CpuInternalMemoryLoadExecutionState& state) noexcept -> bool {
    const auto& decoded = request.instruction;
    const auto& architectural = request.architectural;
    const auto expected_address = request.rs_value +
        static_cast<std::uint32_t>(decoded.immediate);
    const auto expected_width = cpu_internal_memory_load_width(decoded.operation);
    const bool merge = decoded.operation == Operation::lwl ||
        decoded.operation == Operation::lwr;
    const auto expected_internal_address = merge
        ? expected_address & ~3U : expected_address;

    if (state.instruction.phase != CpuInstructionContinuationPhase::idle ||
        state.memory.phase != CpuInternalMemoryPhase::idle ||
        state.result_consumed || !decoded.supported() ||
        !is_load_operation(decoded.operation) || expected_width == 0U ||
        decoded.raw != architectural.instruction_word ||
        request.instruction_pc != architectural.instruction_pc ||
        request.next_pc != architectural.next_pc ||
        request.in_delay_slot != architectural.in_delay_slot ||
        request.rs_value + static_cast<std::uint32_t>(decoded.immediate) !=
            architectural.virtual_address ||
        architectural.virtual_address != expected_address ||
        decoded.rt != architectural.destination_register ||
        request.rt_value != architectural.destination_value_before ||
        architectural.transfer_bytes != expected_width ||
        architectural.merges_destination != merge ||
        architectural.destination_register >= 32U ||
        architectural.pending_load_register >= 32U ||
        (architectural.pending_load_valid &&
            architectural.pending_load_register == 0U) ||
        request.internal.virtual_address != expected_internal_address ||
        request.internal.transfer_bytes != expected_width ||
        !cpu_internal_memory_request_matches_mapping(request.internal) ||
        ((decoded.operation == Operation::lh ||
          decoded.operation == Operation::lhu) &&
            (expected_address & 1U) != 0U) ||
        (decoded.operation == Operation::lw &&
            (expected_address & 3U) != 0U))
        return false;

    CpuInternalMemoryLoadExecutionState next{};
    next.architectural_request = architectural;
    if (!capture_cpu_instruction_continuation(
            decoded, request.instruction_pc, request.next_pc,
            request.in_delay_slot, request.rs_value, request.rt_value,
            next.instruction) ||
        !suspend_cpu_instruction_continuation(
            next.instruction, architectural.virtual_address) ||
        !begin_cpu_internal_memory_transaction(
            request.internal, next.memory))
        return false;

    state = next;
    return cpu_internal_memory_load_execution_is_coherent(state);
}

// One call performs at most one driver step. Waiting transactions retain the
// exact instruction snapshot; a completed memory sample is copied into the
// continuation once and survives arbitrary caller/interpreter suspension.
template <typename Bus, typename Cpu, typename Scheduler, typename InterruptSync>
[[nodiscard]] inline auto step_cpu_internal_memory_load_execution(
    void* context,
    CpuInternalMemoryGrantCheck grant_check,
    CpuInternalMemoryReadPrepare prepare_read,
    CpuInternalMemorySampleReader reader,
    CpuInternalMemoryLoadExecutionState& state,
    Bus& bus,
    Cpu& cpu,
    Scheduler& scheduler,
    InterruptSync&& synchronize_interrupts) noexcept
    -> CpuInternalMemoryStepResult {
    if (!cpu_internal_memory_load_execution_is_coherent(state) ||
        state.result_consumed ||
        state.instruction.phase != CpuInstructionContinuationPhase::suspended)
        return CpuInternalMemoryStepResult::invalid_request;

    const auto result = step_cpu_internal_memory_transaction(
        context, grant_check, prepare_read, reader, state.memory,
        bus, cpu, scheduler, synchronize_interrupts);
    if (result != CpuInternalMemoryStepResult::completed)
        return result;

    if (!sample_cpu_instruction_continuation(
            state.memory.sampled_value, state.instruction))
        return CpuInternalMemoryStepResult::invalid_request;
    return cpu_internal_memory_load_execution_is_coherent(state)
        ? CpuInternalMemoryStepResult::completed
        : CpuInternalMemoryStepResult::invalid_request;
}

// Transform the retained raw sample using the same pure load semantics as the
// synchronous interpreter. No second bus read is possible on this path.
[[nodiscard]] constexpr auto complete_cpu_internal_memory_load_execution(
    CpuInternalMemoryLoadExecutionState& state) noexcept -> bool {
    if (!cpu_internal_memory_load_execution_is_coherent(state) ||
        state.result_consumed ||
        state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        !state.instruction.sample_valid)
        return false;

    std::uint32_t transformed = 0U;
    if (!transform_cpu_memory_load(
            state.instruction.instruction.operation,
            state.instruction.effective_address,
            state.instruction.sampled_value,
            state.instruction.destination_value_before,
            transformed))
        return false;

    auto next = state;
    if (!prepare_cpu_instruction_resume(transformed, next.instruction))
        return false;
    state = next;
    return cpu_internal_memory_load_execution_is_coherent(state);
}

[[nodiscard]] constexpr auto consume_cpu_internal_memory_load_execution(
    CpuInternalMemoryLoadExecutionResult& output,
    CpuInternalMemoryLoadExecutionState& state) noexcept -> bool {
    if (!cpu_internal_memory_load_execution_is_coherent(state) ||
        state.result_consumed ||
        state.instruction.phase !=
            CpuInstructionContinuationPhase::ready_to_resume)
        return false;

    CpuInternalMemoryResult memory_result{};
    auto next = state;
    if (!consume_cpu_internal_memory_transaction(memory_result, next.memory) ||
        memory_result.value != next.instruction.sampled_value ||
        memory_result.request.virtual_address !=
            (next.instruction.instruction.operation == Operation::lwl ||
             next.instruction.instruction.operation == Operation::lwr
                ? next.instruction.effective_address & ~3U
                : next.instruction.effective_address))
        return false;

    const auto& architectural = next.architectural_request;
    output = {
        architectural.instruction_pc,
        architectural.instruction_word,
        architectural.virtual_address,
        next.instruction.sampled_value,
        next.instruction.result_value,
        architectural.next_pc,
        architectural.pending_load_value,
        architectural.destination_register,
        architectural.pending_load_register,
        architectural.in_delay_slot,
        architectural.pending_load_valid
    };
    next.result_consumed = true;
    state = next;
    return cpu_internal_memory_load_execution_is_coherent(state);
}

// The caller acknowledges retirement only after applying the staged GPR,
// pending-load and PC/delay-slot effects to CpuState.
[[nodiscard]] constexpr auto retire_cpu_internal_memory_load_execution(
    CpuInternalMemoryLoadExecutionState& state) noexcept -> bool {
    if (!cpu_internal_memory_load_execution_is_coherent(state) ||
        !state.result_consumed)
        return false;
    state = {};
    return true;
}

// Atomically publish a completed load into the architectural CPU state.
// The captured instruction context is checked against the live PC, source and
// destination snapshots, delay-slot state and prior delayed-load pipeline
// entry before any architectural register is changed.
[[nodiscard]] inline auto commit_cpu_internal_memory_load_execution(
    CpuState& cpu,
    CpuInternalMemoryLoadExecutionResult& output,
    CpuInternalMemoryLoadExecutionState& state) noexcept -> bool {
    if (!cpu_internal_memory_load_execution_is_coherent(state) ||
        state.result_consumed ||
        state.instruction.phase !=
            CpuInstructionContinuationPhase::ready_to_resume)
        return false;

    const auto& instruction = state.instruction;
    const auto& architectural = state.architectural_request;
    if (cpu.pc() != architectural.instruction_pc ||
        cpu.next_pc() != architectural.next_pc ||
        cpu.in_delay_slot() != architectural.in_delay_slot ||
        cpu.read_gpr(instruction.instruction.rs) != instruction.rs_value ||
        cpu.read_gpr(instruction.instruction.rt) !=
            instruction.destination_value_before ||
        cpu.has_pending_load() != architectural.pending_load_valid ||
        cpu.pending_load_register() != architectural.pending_load_register ||
        cpu.pending_load_value() != architectural.pending_load_value)
        return false;

    CpuInternalMemoryLoadExecutionResult result{};
    if (!consume_cpu_internal_memory_load_execution(result, state))
        return false;

    // Match the synchronous interpreter's delayed-load retirement order:
    // advance the sequential PC, publish the previous load, then queue this
    // instruction's result for the following instruction boundary.
    cpu.set_pc(result.next_pc);
    cpu.set_next_pc(result.next_pc + 4U);
    cpu.set_in_delay_slot(false);
    if (result.pending_load_valid)
        cpu.write_gpr(result.pending_load_register, result.pending_load_value);
    cpu.clear_pending_load();
    cpu.schedule_load(result.destination_register, result.result_value);

    output = result;
    return retire_cpu_internal_memory_load_execution(state);
}

[[nodiscard]] constexpr auto cancel_unstarted_cpu_internal_memory_load_execution(
    CpuInternalMemoryLoadExecutionState& state) noexcept -> bool {
    if (!cpu_internal_memory_load_execution_is_coherent(state) ||
        state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        state.instruction.sample_valid ||
        (state.memory.phase != CpuInternalMemoryPhase::issued &&
         state.memory.phase != CpuInternalMemoryPhase::waiting &&
         state.memory.phase != CpuInternalMemoryPhase::granted))
        return false;

    auto next = state;
    if (!cancel_unstarted_cpu_internal_memory_transaction(next.memory) ||
        !cancel_cpu_instruction_continuation(next.instruction))
        return false;
    state = {};
    return true;
}

} // namespace nemesis::mips
