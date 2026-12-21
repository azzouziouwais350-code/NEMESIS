#pragma once

#include <nemesis/mips/cpu_load_dispatcher.hpp>
#include <nemesis/mips/cpu_instruction_continuation.hpp>

#include <cstdint>

namespace nemesis::mips {

// Composite, data-only owner for a single deferred CPU load. It coordinates
// the decoded instruction with the existing memory/bus dispatcher; it does
// not arbitrate the live DMA controller, access memory itself, or advance
// clocks.
struct CpuLoadExecutionState final {
    CpuInstructionContinuation instruction{};
    CpuLoadDispatcherState dispatch{};
    bool result_consumed{};
};

struct CpuLoadExecutionRequest final {
    DecodedInstruction instruction{};
    std::uint32_t instruction_pc{};
    std::uint32_t next_pc{};
    bool in_delay_slot{};
    std::uint32_t rs_value{};
    std::uint32_t rt_value{};
    std::uint32_t effective_address{};
    CpuMemoryLoadRequest memory{};
};

[[nodiscard]] constexpr auto cpu_load_execution_width_matches(
    Operation operation, std::uint8_t bytes) noexcept -> bool {
    switch (operation) {
    case Operation::lb:
    case Operation::lbu:
        return bytes == 1U;
    case Operation::lh:
    case Operation::lhu:
        return bytes == 2U;
    case Operation::lwl:
    case Operation::lw:
    case Operation::lwr:
        return bytes == 4U;
    default:
        return false;
    }
}

[[nodiscard]] constexpr auto cpu_load_execution_is_coherent(
    const CpuLoadExecutionState& state) noexcept -> bool {
    const auto& instruction = state.instruction;
    const auto& memory = state.dispatch.memory;
    const auto& bus = state.dispatch.bus;
    if (instruction.phase == CpuInstructionContinuationPhase::idle ||
        !instruction.instruction.supported() ||
        !is_load_operation(instruction.instruction.operation) ||
        instruction.instruction.raw != memory.request.instruction_word ||
        instruction.instruction_pc != memory.request.instruction_pc ||
        instruction.next_pc != memory.request.next_pc ||
        instruction.in_delay_slot != memory.request.in_delay_slot ||
        !instruction.effective_address_valid ||
        instruction.effective_address != memory.request.virtual_address ||
        instruction.destination_register != memory.request.destination_register ||
        instruction.destination_value_before !=
            memory.request.destination_value_before ||
        instruction.instruction.rt != memory.request.destination_register ||
        instruction.instruction.rs >= 32U ||
        instruction.instruction.rt >= 32U ||
        !cpu_load_execution_width_matches(
            instruction.instruction.operation, memory.request.transfer_bytes) ||
        memory.request.merges_destination !=
            (instruction.instruction.operation == Operation::lwl ||
             instruction.instruction.operation == Operation::lwr) ||
        bus.request.virtual_address != memory.request.virtual_address ||
        bus.request.destination_register != memory.request.destination_register ||
        bus.request.destination_value_before !=
            memory.request.destination_value_before ||
        bus.request.merges_destination != memory.request.merges_destination ||
        static_cast<std::uint8_t>(bus.request.transfer_width) !=
            static_cast<std::uint8_t>(memory.request.transfer_bytes * 8U))
        return false;

    const auto& session = state.dispatch.session;
    const bool no_session = !session.active &&
        session.owner == ExternalBusOwner::none &&
        session.dma_channel == 0xFFU &&
        session.waveform.phase == ExternalBusWaveformPhase::idle;
    const bool active_cpu_session = session.active &&
        session.owner == ExternalBusOwner::cpu &&
        session.dma_channel == 0xFFU &&
        session.waveform.phase != ExternalBusWaveformPhase::idle &&
        session.waveform.phase != ExternalBusWaveformPhase::complete;
    const bool released_cpu_session = !session.active &&
        session.owner == ExternalBusOwner::cpu &&
        session.dma_channel == 0xFFU &&
        session.waveform.phase == ExternalBusWaveformPhase::complete;

    const bool issued = instruction.phase ==
            CpuInstructionContinuationPhase::suspended &&
        memory.phase == CpuMemoryOperationPhase::issued &&
        bus.phase == CpuLoadTransactionPhase::issued &&
        !instruction.sample_valid && !bus.sample_valid &&
        !instruction.result_valid && !state.result_consumed && no_session;

    const bool granted = instruction.phase ==
            CpuInstructionContinuationPhase::suspended &&
        memory.phase == CpuMemoryOperationPhase::pending &&
        bus.phase == CpuLoadTransactionPhase::granted &&
        !instruction.sample_valid && !bus.sample_valid &&
        !instruction.result_valid && !state.result_consumed &&
        (active_cpu_session || released_cpu_session);

    const bool sampled = instruction.phase ==
            CpuInstructionContinuationPhase::suspended &&
        memory.phase == CpuMemoryOperationPhase::pending &&
        bus.phase == CpuLoadTransactionPhase::sampled &&
        instruction.sample_valid && bus.sample_valid &&
        !instruction.result_valid && !state.result_consumed &&
        (active_cpu_session || released_cpu_session);

    const bool completed = instruction.phase ==
            CpuInstructionContinuationPhase::ready_to_resume &&
        memory.phase == CpuMemoryOperationPhase::completed &&
        bus.phase == CpuLoadTransactionPhase::completed &&
        instruction.sample_valid && bus.sample_valid &&
        instruction.result_valid && !state.result_consumed && released_cpu_session;

    const bool consumed = instruction.phase ==
            CpuInstructionContinuationPhase::ready_to_resume &&
        memory.phase == CpuMemoryOperationPhase::idle &&
        bus.phase == CpuLoadTransactionPhase::idle &&
        instruction.sample_valid && instruction.result_valid &&
        state.result_consumed && no_session;

    return issued || granted || sampled || completed || consumed;
}

[[nodiscard]] constexpr auto begin_cpu_load_execution(
    const CpuLoadExecutionRequest& request,
    const ExternalBusTransactionPlan& plan,
    CpuLoadExecutionState& state) noexcept -> bool {
    const auto& instruction = request.instruction;
    const auto& memory = request.memory;
    const bool merge = instruction.operation == Operation::lwl ||
        instruction.operation == Operation::lwr;
    const auto expected_address = request.rs_value +
        static_cast<std::uint32_t>(instruction.immediate);

    if (state.instruction.phase != CpuInstructionContinuationPhase::idle ||
        state.dispatch.memory.phase != CpuMemoryOperationPhase::idle ||
        state.dispatch.bus.phase != CpuLoadTransactionPhase::idle ||
        state.dispatch.session.active || state.result_consumed ||
        !instruction.supported() || !is_load_operation(instruction.operation) ||
        instruction.raw != memory.instruction_word ||
        request.instruction_pc != memory.instruction_pc ||
        request.next_pc != memory.next_pc ||
        request.in_delay_slot != memory.in_delay_slot ||
        request.effective_address != memory.virtual_address ||
        request.effective_address != expected_address ||
        instruction.rt != memory.destination_register ||
        request.rt_value != memory.destination_value_before ||
        !cpu_load_execution_width_matches(
            instruction.operation, memory.transfer_bytes) ||
        memory.merges_destination != merge)
        return false;

    CpuLoadExecutionState next{};
    if (!capture_cpu_instruction_continuation(
            instruction, request.instruction_pc, request.next_pc,
            request.in_delay_slot, request.rs_value, request.rt_value,
            next.instruction) ||
        !suspend_cpu_instruction_continuation(
            next.instruction, request.effective_address) ||
        !begin_cpu_load_dispatch(
            memory, plan, next.dispatch))
        return false;

    // The dispatcher validates virtual/physical address and transfer width.
    // Publish the instruction and bus/memory halves together only on success.
    state = next;
    return true;
}

[[nodiscard]] constexpr auto start_cpu_load_execution(
    const ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    CpuLoadExecutionState& state) noexcept -> bool {
    if (state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        state.instruction.sample_valid || state.result_consumed ||
        !cpu_load_execution_is_coherent(state))
        return false;
    auto next = state;
    if (!start_cpu_load_dispatch_session(
            arbiter, plan, timing, next.dispatch))
        return false;
    state = next;
    return true;
}

[[nodiscard]] constexpr auto read_cpu_load_execution_at_active_strobe(
    void* context,
    CpuLoadSampleReader reader,
    const ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    CpuLoadExecutionState& state) noexcept -> bool {
    if (state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        state.instruction.sample_valid || state.result_consumed ||
        !cpu_load_execution_is_coherent(state))
        return false;

    auto next = state;
    if (!read_cpu_load_dispatch_at_active_strobe(
            context, reader, arbiter, plan, timing, next.dispatch) ||
        !sample_cpu_instruction_continuation(
            next.dispatch.bus.sampled_value, next.instruction))
        return false;
    state = next;
    return true;
}

[[nodiscard]] constexpr auto advance_cpu_load_execution_one_cycle(
    ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionPlan& plan,
    const ExternalBusStrobeTiming& timing,
    CpuLoadExecutionState& state) noexcept -> bool {
    if (state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        state.result_consumed || !cpu_load_execution_is_coherent(state))
        return false;
    auto next = state;
    auto next_arbiter = arbiter;
    if (!advance_cpu_load_dispatch_one_cycle(
            next_arbiter, plan, timing, next.dispatch))
        return false;
    arbiter = next_arbiter;
    state = next;
    return true;
}

[[nodiscard]] constexpr auto complete_cpu_load_execution(
    std::uint32_t transformed_value,
    CpuLoadExecutionState& state) noexcept -> bool {
    if (state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        !state.instruction.sample_valid || state.result_consumed ||
        !cpu_load_execution_is_coherent(state))
        return false;
    auto next = state;
    if (!complete_cpu_load_dispatch(transformed_value, next.dispatch) ||
        !prepare_cpu_instruction_resume(transformed_value, next.instruction))
        return false;
    state = next;
    return true;
}

[[nodiscard]] constexpr auto consume_cpu_load_execution(
    CpuMemoryLoadPipelineResult& output,
    CpuLoadExecutionState& state) noexcept -> bool {
    if (state.instruction.phase !=
            CpuInstructionContinuationPhase::ready_to_resume ||
        !state.instruction.result_valid || state.result_consumed ||
        !cpu_load_execution_is_coherent(state))
        return false;
    auto next = state;
    if (!consume_cpu_load_dispatch(next.dispatch, output))
        return false;
    next.result_consumed = true;
    state = next;
    return true;
}

// Call only after the caller has committed the staged instruction effects to
// architectural CPU state. This is a lifecycle acknowledgement, not a commit
// of GPR/PC state by this data-only coordinator.
[[nodiscard]] constexpr auto retire_cpu_load_execution(
    CpuLoadExecutionState& state) noexcept -> bool {
    if (!state.result_consumed ||
        state.instruction.phase !=
            CpuInstructionContinuationPhase::ready_to_resume ||
        state.dispatch.memory.phase != CpuMemoryOperationPhase::idle ||
        state.dispatch.bus.phase != CpuLoadTransactionPhase::idle ||
        state.dispatch.session.active)
        return false;
    state = {};
    return true;
}

// Ordinary cancellation is deliberately restricted to the pre-sample,
// not-yet-active phase. Once a sample has occurred, only completion,
// architectural exception supersession, or reset may dispose of it.
[[nodiscard]] constexpr auto cancel_unstarted_cpu_load_execution(
    CpuLoadExecutionState& state) noexcept -> bool {
    if (state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        state.instruction.sample_valid || state.result_consumed ||
        state.dispatch.session.active ||
        state.dispatch.memory.phase != CpuMemoryOperationPhase::issued ||
        state.dispatch.bus.phase != CpuLoadTransactionPhase::issued)
        return false;
    auto next = state;
    if (!cancel_unstarted_cpu_load_dispatch(next.dispatch))
        return false;
    next.instruction = {};
    state = next;
    return true;
}

// A composite reset is legal only after the shared bus scheduler has
// already returned to idle. This prevents a CPU-local reset from abandoning
// an active external-bus waveform or silently stealing DMA ownership.
[[nodiscard]] constexpr auto reset_cpu_load_execution_after_bus_reset(
    const ExternalBusArbiterState& arbiter,
    CpuLoadExecutionState& state) noexcept -> bool {
    if (arbiter.owner != ExternalBusOwner::none ||
        arbiter.dma_channel != 0xFFU ||
        state.dispatch.session.active ||
        state.dispatch.session.owner != ExternalBusOwner::none ||
        state.dispatch.session.waveform.phase != ExternalBusWaveformPhase::idle ||
        state.dispatch.session.dma_channel != 0xFFU)
        return false;
    state = {};
    return true;
}

} // namespace nemesis::mips
