#pragma once

#include <nemesis/mips/cpu_state.hpp>
#include <nemesis/mips/external_bus_transaction.hpp>

#include <cstdint>

namespace nemesis::mips {

inline constexpr std::uint8_t cop0_bad_vaddr = 8U;
inline constexpr std::uint8_t cop0_status = 12U;
inline constexpr std::uint8_t cop0_cause = 13U;
inline constexpr std::uint8_t cop0_epc = 14U;
inline constexpr std::uint32_t cop0_status_bev = 1U << 22U;
inline constexpr std::uint32_t cop0_status_ku_current = 1U << 1U;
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

// The pending load belongs to an older, already-retired instruction. A
// precise exception flushes younger work but must preserve that older
// instruction's register writeback.
inline auto retire_pending_load_before_exception(CpuState& state) noexcept -> void {
    if (state.has_pending_load())
        state.write_gpr(state.pending_load_register(), state.pending_load_value());
    state.clear_pending_load();
}

// Apply a previously staged exception outcome to architectural CPU state.
// Validation happens before the first write so malformed records are atomic no-ops.
[[nodiscard]] inline auto apply_cpu_instruction_exception(
    const CpuInstructionException& exception,
    CpuState& state) noexcept -> bool {
    const auto code = exception.code;
    const bool supported_code = code == 0U || (code >= 4U && code <= 12U);
    const bool address_error = code == 4U || code == 5U;
    const auto expected_vector =
        (exception.status & cop0_status_bev) != 0U
            ? 0xBFC00180U : 0x80000080U;
    const auto expected_cause =
        static_cast<std::uint32_t>(code) << 2U;
    if (!exception.valid || !supported_code ||
        exception.interrupt != (code == 0U) ||
        (exception.bad_vaddr_valid && !address_error) ||
        !exception.retire_pending_load ||
        (exception.interrupt &&
            ((exception.status & 0x4U) == 0U ||
             (exception.status & exception.cause & 0x0000FF00U) == 0U)) ||
        (exception.cause & 0x7CU) != expected_cause ||
        ((exception.cause & cop0_cause_branch_delay) != 0U) !=
            exception.branch_delay ||
        exception.vector_pc != expected_vector ||
        exception.vector_next_pc != expected_vector + 4U)
        return false;

    state.write_cop0(cop0_epc, exception.epc);
    state.write_cop0(cop0_cause, exception.cause);
    if (exception.bad_vaddr_valid)
        state.write_cop0(cop0_bad_vaddr, exception.bad_vaddr);
    state.write_cop0(cop0_status, exception.status);
    state.set_pc(exception.vector_pc);
    state.set_next_pc(exception.vector_next_pc);
    state.set_in_delay_slot(false);
    retire_pending_load_before_exception(state);
    return true;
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
    bool update_bad_vaddr = false) noexcept -> void {
    const auto old_status = state.read_cop0(cop0_status);
    const auto old_cause = state.read_cop0(cop0_cause);
    const auto was_delay_slot = state.in_delay_slot();

    state.write_cop0(cop0_epc, was_delay_slot ? state.pc() - 4U : state.pc());
    auto cause = old_cause & 0x0000FF00U;
    cause |= static_cast<std::uint32_t>(code) << 2U;
    if (was_delay_slot) cause |= cop0_cause_branch_delay;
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
    retire_pending_load_before_exception(state);
}

} // namespace nemesis::mips
