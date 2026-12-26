#pragma once

#include <nemesis/mips/cpu_state.hpp>
#include <nemesis/mips/external_bus_transaction.hpp>

#include <cstdint>

namespace nemesis::mips {

inline constexpr std::uint8_t cop0_bad_vaddr = 8U;
inline constexpr std::uint8_t cop0_status = 12U;
inline constexpr std::uint8_t cop0_cause = 13U;
inline constexpr std::uint8_t cop0_epc = 14U;
inline constexpr std::uint8_t cop0_bpc = 3U;
inline constexpr std::uint8_t cop0_bda = 5U;
inline constexpr std::uint8_t cop0_tar = 6U;
inline constexpr std::uint8_t cop0_dcic = 7U;
inline constexpr std::uint8_t cop0_bdam = 9U;
inline constexpr std::uint8_t cop0_bpcm = 11U;
inline constexpr std::uint32_t cop0_dcic_db = 1U << 0U;
inline constexpr std::uint32_t cop0_dcic_pc = 1U << 1U;
inline constexpr std::uint32_t cop0_dcic_da = 1U << 2U;
inline constexpr std::uint32_t cop0_dcic_read = 1U << 3U;
inline constexpr std::uint32_t cop0_dcic_write = 1U << 4U;
inline constexpr std::uint32_t cop0_dcic_trace = 1U << 5U;
inline constexpr std::uint32_t cop0_dcic_discard_stores_mask = 3U << 12U;
inline constexpr std::uint32_t cop0_dcic_de = 1U << 23U;
inline constexpr std::uint32_t cop0_dcic_pce = 1U << 24U;
inline constexpr std::uint32_t cop0_dcic_dae = 1U << 25U;
inline constexpr std::uint32_t cop0_dcic_dr = 1U << 26U;
inline constexpr std::uint32_t cop0_dcic_dw = 1U << 27U;
inline constexpr std::uint32_t cop0_dcic_te = 1U << 28U;
inline constexpr std::uint32_t cop0_dcic_kd = 1U << 29U;
inline constexpr std::uint32_t cop0_dcic_ud = 1U << 30U;
inline constexpr std::uint32_t cop0_dcic_tr = 1U << 31U;
inline constexpr std::uint32_t cop0_status_bev = 1U << 22U;
inline constexpr std::uint32_t cop0_status_ku_current = 1U << 1U;
inline constexpr std::uint32_t cop0_cause_branch_taken = 1U << 30U;
inline constexpr std::uint32_t cop0_cause_branch_delay = 1U << 31U;

enum class ExceptionCode : std::uint8_t {
    interrupt = 0,
    address_error_load = 4,
    address_error_store = 5,
    instruction_bus_error = 6,
    data_bus_error = 7,
    syscall = 8,
    breakpoint = 9,
    reserved_instruction = 10,
    coprocessor_unusable = 11,
    overflow = 12
};

[[nodiscard]] inline auto interrupt_pending(const CpuState& state) noexcept -> bool {
    const auto status = state.read_cop0(cop0_status);
    const auto cause = state.read_cop0(cop0_cause);
    return (status & 0x00000001U) != 0U &&
        (status & cause & 0x0000FF00U) != 0U;
}

// Apply a previously staged exception outcome to architectural CPU state.
// Validation happens before the first write so malformed records are atomic no-ops.
[[nodiscard]] inline auto apply_cpu_instruction_exception(
    const CpuInstructionException& exception,
    CpuState& state) noexcept -> bool {
    const auto code = exception.code;
    const bool supported_code = code == 0U || (code >= 4U && code <= 12U);
    const bool address_error = code == 4U || code == 5U;
    const bool bev = (exception.status & cop0_status_bev) != 0U;
    const bool general_class =
        exception.exception_class == CpuInstructionExceptionClass::general;
    const bool debug_class =
        exception.exception_class == CpuInstructionExceptionClass::debug;
    const auto expected_vector = debug_class
        ? (bev ? 0xBFC00140U : 0x80000040U)
        : (bev ? 0xBFC00180U : 0x80000080U);
    const auto expected_cause =
        static_cast<std::uint32_t>(code) << 2U;
    if (!exception.valid || !supported_code ||
        (!general_class && !debug_class) ||
        (debug_class && (code != 9U || exception.interrupt ||
            exception.bad_vaddr_valid ||
            (exception.debug_status_set_bits & ~0x3FU) != 0U)) ||
        (general_class && exception.debug_status_set_bits != 0U) ||
        exception.interrupt != (code == 0U) ||
        (exception.bad_vaddr_valid && !address_error) ||
        !exception.cancel_pending_load ||
        (exception.interrupt &&
            ((exception.status & 0x4U) == 0U ||
             (exception.status & exception.cause & 0x0000FF00U) == 0U)) ||
        (exception.cause & 0x7CU) != expected_cause ||
        ((exception.cause & cop0_cause_branch_delay) != 0U) !=
            exception.branch_delay ||
        (exception.branch_taken && !exception.branch_delay) ||
        exception.target_address_valid != exception.branch_taken ||
        ((exception.cause & cop0_cause_branch_taken) != 0U) !=
            exception.branch_taken ||
        (!exception.target_address_valid && exception.target_address != 0U) ||
        exception.vector_pc != expected_vector ||
        exception.vector_next_pc != expected_vector + 4U)
        return false;

    if (debug_class)
        state.write_cop0(cop0_dcic, state.read_cop0(cop0_dcic) |
            exception.debug_status_set_bits);
    if (exception.target_address_valid)
        state.write_cop0(cop0_tar, exception.target_address);
    state.write_cop0(cop0_epc, exception.epc);
    state.write_cop0(cop0_cause, exception.cause);
    if (exception.bad_vaddr_valid)
        state.write_cop0(cop0_bad_vaddr, exception.bad_vaddr);
    state.write_cop0(cop0_status, exception.status);
    state.set_pc(exception.vector_pc);
    state.set_next_pc(exception.vector_next_pc);
    state.set_in_delay_slot(false);
    state.clear_pending_load();
    // Exception entry flushes the shadow pipeline observer before handler execution.
    state.cpu_pipeline_state().clear_stages();
    state.cpu_pipeline_state().last_completed_instruction().clear();
    return true;
}

// Enter a COP0 debug exception through the same staged, validated path as
// ordinary exceptions. Debug status flags are published atomically with entry.
[[nodiscard]] inline auto raise_debug_exception(
    CpuState& state,
    std::uint32_t debug_status_set_bits) noexcept -> bool {
    CpuInstructionContinuation continuation{};
    continuation.phase = CpuInstructionContinuationPhase::captured;
    continuation.instruction_pc = state.pc();
    continuation.in_delay_slot = state.in_delay_slot();

    CpuInstructionException exception{};
    if (!stage_cpu_instruction_exception(
            static_cast<std::uint8_t>(ExceptionCode::breakpoint), false,
            state.read_cop0(cop0_status), state.read_cop0(cop0_cause),
            0U, false, continuation, CpuInstructionExceptionClass::debug,
            debug_status_set_bits, state.delay_slot_branch_taken(),
            state.delay_slot_target_address()) ||
        !take_cpu_instruction_exception(exception, continuation))
        return false;
    return apply_cpu_instruction_exception(exception, state);
}

// Exception application coupled to the resumable CPU-load lifecycle.
// Only idle/idle, completed/completed, or faulted/idle pairs are safe to
// discard here. An issued/pending/granted/sampled bus operation may still own
// the external bus waveform and must be resolved by its bus executor first.
[[nodiscard]] inline auto apply_cpu_instruction_exception(
    const CpuInstructionException& exception,
    CpuState& state,
    CpuMemoryLoadState& memory_load,
    CpuLoadTransactionState& bus_load) noexcept -> bool {
    const bool both_idle =
        memory_load.phase == CpuMemoryOperationPhase::idle &&
        bus_load.phase == CpuLoadTransactionPhase::idle;
    const bool both_completed =
        memory_load.phase == CpuMemoryOperationPhase::completed &&
        bus_load.phase == CpuLoadTransactionPhase::completed;
    const bool pre_sample_fault =
        memory_load.phase == CpuMemoryOperationPhase::faulted &&
        bus_load.phase == CpuLoadTransactionPhase::idle;
    if (!both_idle && !both_completed && !pre_sample_fault)
        return false;

    auto next_memory = memory_load;
    auto next_bus = bus_load;
    if (both_completed) {
        // The bus read is already irreversible, but exception entry supersedes
        // the faulting instruction. Discard its retained result only as part of
        // this atomic architectural exception transition; never retry the read.
        next_memory = {};
        next_bus = {};
    } else if (!both_idle &&
               !cancel_cpu_memory_load_pipeline(next_memory, next_bus)) {
        return false;
    }
    if (!apply_cpu_instruction_exception(exception, state))
        return false;
    memory_load = next_memory;
    bus_load = next_bus;
    return true;
}


// Exception application guarded by the external bus session lifecycle.
// A live CPU waveform or an inconsistent arbiter owner must be resolved by
// its executor. A coherent DMA waveform is independent of CPU exception entry
// and remains untouched; completed waveforms are accepted only after release.
[[nodiscard]] inline auto apply_cpu_instruction_exception(
    const CpuInstructionException& exception,
    CpuState& state,
    CpuMemoryLoadState& memory_load,
    CpuLoadTransactionState& bus_load,
    const ExternalBusArbiterState& arbiter,
    const ExternalBusTransactionSession& session) noexcept -> bool {
    const bool no_session = session.owner == ExternalBusOwner::none &&
        session.waveform.phase == ExternalBusWaveformPhase::idle &&
        session.dma_channel == 0xFFU && !session.active &&
        arbiter.owner == ExternalBusOwner::none &&
        arbiter.dma_channel == 0xFFU;
    const bool completed_cpu_session = !session.active &&
        session.owner == ExternalBusOwner::cpu &&
        session.dma_channel == 0xFFU &&
        session.waveform.phase == ExternalBusWaveformPhase::complete &&
        arbiter.owner == ExternalBusOwner::none &&
        arbiter.dma_channel == 0xFFU;
    const bool completed_dma_session = !session.active &&
        session.owner == ExternalBusOwner::dma &&
        session.dma_channel < 7U &&
        session.waveform.phase == ExternalBusWaveformPhase::complete &&
        arbiter.owner == ExternalBusOwner::none &&
        arbiter.dma_channel == 0xFFU;
    const bool completed_session =
        completed_cpu_session || completed_dma_session;
    const bool independent_dma_session =
        session.owner == ExternalBusOwner::dma &&
        session.waveform.phase != ExternalBusWaveformPhase::idle &&
        session.waveform.phase != ExternalBusWaveformPhase::complete &&
        external_bus_session_matches_owner(arbiter, session);
    // An active CPU session may still be the faulting operation. A matching
    // DMA session is independent and remains untouched while CPU exception
    // state is applied; an untracked DMA owner is conservatively rejected.
    if ((!no_session && !completed_session && !independent_dma_session) ||
        (arbiter.owner == ExternalBusOwner::cpu))
        return false;
    return apply_cpu_instruction_exception(
        exception, state, memory_load, bus_load);
}

// Enters the R3000A general exception vector and records EPC/Cause/Status.
// BadVAddr is updated only for address-error exceptions.
inline auto raise_exception(
    CpuState& state,
    ExceptionCode code,
    std::uint32_t bad_vaddr = 0U,
    bool update_bad_vaddr = false,
    std::uint8_t coprocessor_number = 0U) noexcept -> void {
    const auto old_status = state.read_cop0(cop0_status);
    const auto old_cause = state.read_cop0(cop0_cause);
    const auto was_delay_slot = state.in_delay_slot();

    state.write_cop0(cop0_epc, was_delay_slot ? state.pc() - 4U : state.pc());
    auto cause = old_cause & 0x0000FF00U;
    cause |= static_cast<std::uint32_t>(code) << 2U;
    if (code == ExceptionCode::coprocessor_unusable)
        cause |= (static_cast<std::uint32_t>(coprocessor_number) & 3U) << 28U;
    if (was_delay_slot) cause |= cop0_cause_branch_delay;
    const bool branch_taken = state.delay_slot_branch_taken();
    if (branch_taken) {
        cause |= cop0_cause_branch_taken;
        state.write_cop0(cop0_tar, state.delay_slot_target_address());
    }
    state.write_cop0(cop0_cause, cause);

    if (update_bad_vaddr) state.write_cop0(cop0_bad_vaddr, bad_vaddr);

    const auto stacked_status = (old_status & ~0x3FU) |
        ((old_status << 2U) & 0x3FU);
    state.write_cop0(cop0_status, stacked_status);

    const auto vector = (old_status & cop0_status_bev) != 0U
        ? 0xBFC00180U
        : 0x80000080U;
    state.set_pc(vector);
    state.set_next_pc(vector + 4U);
    state.set_in_delay_slot(false);
    state.clear_pending_load();
    // Keep direct exception entry consistent with staged exception application.
    state.cpu_pipeline_state().clear_stages();
    state.cpu_pipeline_state().last_completed_instruction().clear();
}

} // namespace nemesis::mips
