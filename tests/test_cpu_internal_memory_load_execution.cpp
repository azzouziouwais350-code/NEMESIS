#include <nemesis/mips/cpu_internal_memory_load_execution.hpp>
#include <nemesis/mips/exception.hpp>
#include <nemesis/mips/interpreter.hpp>
#include <nemesis/mips/cpu_shared_clock_scheduler.hpp>
#include <nemesis/mips/cpu_state.hpp>
#include <nemesis/mips/cpu_write_buffer.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <cstdint>

namespace {

struct LoadProbe final {
    bool grant{};
    bool reader_succeeds{true};
    bool prepare_succeeds{true};
    std::uint32_t prepares{};
    std::uint32_t grants{};
    std::uint32_t reads{};
    std::uint32_t value{};
};

struct LiveLoadProbe final {
    nemesis::mips::PsxBus* bus{};
    nemesis::mips::CpuState* cpu{};
    nemesis::mips::CpuSharedClockScheduler* scheduler{};
    std::uint32_t prepares{};
    std::uint32_t grants{};
    std::uint32_t reads{};
};

auto live_prepare_load(void* context,
    const nemesis::mips::CpuInternalMemoryRequest& request) noexcept -> bool {
    auto& probe = *static_cast<LiveLoadProbe*>(context);
    ++probe.prepares;
    nemesis::mips::CpuWriteBuffer write_buffer{
        *probe.bus, *probe.cpu, *probe.scheduler};
    return write_buffer.prepare_read_ordering(request.virtual_address) ==
            nemesis::mips::MemoryAccess::success &&
        !write_buffer.clock_failed();
}

auto live_grant_load(void* context, std::uint32_t address) noexcept -> bool {
    auto& probe = *static_cast<LiveLoadProbe*>(context);
    ++probe.grants;
    return probe.bus->cpu_bus_available_for(address, true);
}

auto live_read_load(void* context,
    const nemesis::mips::CpuInternalMemoryRequest& request,
    std::uint32_t& value) noexcept -> bool {
    auto& probe = *static_cast<LiveLoadProbe*>(context);
    ++probe.reads;
    if (request.transfer_bytes == 1U) {
        std::uint8_t sample = 0U;
        if (probe.bus->read8(request.virtual_address, sample) !=
            nemesis::mips::MemoryAccess::success) return false;
        value = sample;
        return true;
    }
    if (request.transfer_bytes == 2U) {
        std::uint16_t sample = 0U;
        if (probe.bus->read16(request.virtual_address, sample) !=
            nemesis::mips::MemoryAccess::success) return false;
        value = sample;
        return true;
    }
    return probe.bus->read32(request.virtual_address, value) ==
        nemesis::mips::MemoryAccess::success;
}

struct LoadBus final {
    std::uint32_t cycles{};
    auto advance_cpu_cycles(std::uint32_t count) noexcept -> void {
        cycles += count;
    }
};

struct LoadCpu final {
    std::uint32_t hilo_cycles{};
    auto advance_hilo_cycles(std::uint32_t count) noexcept -> void {
        hilo_cycles += count;
    }
};

auto prepare_load(void* context,
    const nemesis::mips::CpuInternalMemoryRequest&) noexcept -> bool {
    auto& probe = *static_cast<LoadProbe*>(context);
    ++probe.prepares;
    return probe.prepare_succeeds;
}

auto grant_load(void* context, std::uint32_t) noexcept -> bool {
    auto& probe = *static_cast<LoadProbe*>(context);
    ++probe.grants;
    return probe.grant;
}

auto read_load(void* context,
    const nemesis::mips::CpuInternalMemoryRequest&,
    std::uint32_t& value) noexcept -> bool {
    auto& probe = *static_cast<LoadProbe*>(context);
    ++probe.reads;
    if (!probe.reader_succeeds) {
        // A failing callback may have written a partial value. The transaction
        // must not publish it into its sampled state.
        value = 0xDEADBEEFU;
        return false;
    }
    value = probe.value;
    return true;
}

auto differential_load_case(
    nemesis::mips::Operation operation,
    std::uint32_t opcode,
    std::uint32_t offset,
    bool in_delay_slot,
    std::uint32_t prior_load_register = 6U) noexcept -> bool {
    using namespace nemesis::mips;
    constexpr std::uint32_t pc = 0x80001000U;
    constexpr std::uint32_t next_pc = 0x80001004U;
    constexpr std::uint32_t base = 0x80000200U;
    constexpr std::uint32_t old_rt = 0x89ABCDEFU;
    constexpr std::uint32_t prior_load = 0x13579BDFU;
    constexpr std::uint32_t memory_word = 0x80F17E2DU;
    const std::uint32_t raw =
        (opcode << 26U) | (1U << 21U) | (2U << 16U) | offset;

    const auto decoded = decode(raw);
    if (!decoded.supported() || decoded.operation != operation)
        return false;

    PsxBus synchronous_bus{};
    PsxBus deferred_bus{};
    if (synchronous_bus.write32(base, memory_word) != MemoryAccess::success ||
        deferred_bus.write32(base, memory_word) != MemoryAccess::success)
        return false;

    CpuState synchronous{};
    CpuState deferred{};
    for (auto* state : {&synchronous, &deferred}) {
        state->set_pc(pc);
        state->set_next_pc(next_pc);
        state->set_in_delay_slot(in_delay_slot);
        state->write_gpr(1U, base);
        state->write_gpr(2U, old_rt);
        state->schedule_load(prior_load_register, prior_load);
    }

    if (execute_instruction(synchronous, decoded, synchronous_bus) !=
        StepResult::executed)
        return false;

    const auto address = base + offset;
    const auto width = cpu_internal_memory_load_width(operation);
    const bool merge = operation == Operation::lwl ||
        operation == Operation::lwr;
    const CpuMemoryLoadRequest architectural{
        pc, raw, address, old_rt, 2U, width, merge, next_pc,
        prior_load, static_cast<std::uint8_t>(prior_load_register),
        in_delay_slot, true
    };
    const CpuInternalMemoryRequest internal{
        merge ? address & ~3U : address,
        width, CpuInternalMemoryRegion::main_ram
    };
    CpuInternalMemoryLoadExecutionRequest request{
        decoded, pc, next_pc, in_delay_slot, base, old_rt,
        architectural, internal
    };
    CpuInternalMemoryLoadExecutionState execution{};
    if (!begin_cpu_internal_memory_load_execution(request, execution))
        return false;

    CpuSharedClockScheduler scheduler{};
    LiveLoadProbe probe{&deferred_bus, &deferred, &scheduler};
    LoadBus clock_bus{};
    LoadCpu clock_cpu{};
    const auto synchronize = []() noexcept {};
    if (step_cpu_internal_memory_load_execution(
            &probe, live_grant_load, live_prepare_load, live_read_load,
            execution, clock_bus, clock_cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::completed ||
        probe.prepares != 1U || probe.grants != 1U || probe.reads != 1U ||
        !complete_cpu_internal_memory_load_execution(execution))
        return false;

    CpuInternalMemoryLoadExecutionResult result{};
    CpuState mismatched_cpu = deferred;
    mismatched_cpu.write_gpr(1U, base + 4U);
    if (commit_cpu_internal_memory_load_execution(
            mismatched_cpu, result, execution) ||
        !cpu_internal_memory_load_execution_is_coherent(execution) ||
        execution.instruction.phase !=
            CpuInstructionContinuationPhase::ready_to_resume ||
        !commit_cpu_internal_memory_load_execution(deferred, result, execution) ||
        result.instruction_pc != pc || result.instruction_word != raw ||
        result.effective_address != address ||
        result.destination_register != 2U ||
        result.result_value != synchronous.pending_load_value() ||
        execution.instruction.phase != CpuInstructionContinuationPhase::idle)
        return false;

    const auto& resumed_history =
        deferred.cpu_pipeline_state().last_completed_instruction();
    if (!resumed_history.valid ||
        resumed_history.successor_pc != next_pc ||
        resumed_history.gpr_write_mask != (1U << 2U) ||
        resumed_history.destination_register != 2U ||
        !resumed_history.writeback_pending)
        return false;

    const auto committed_history = resumed_history;
    if (commit_cpu_internal_memory_load_execution(deferred, result, execution))
        return false;
    const auto& history_after_duplicate =
        deferred.cpu_pipeline_state().last_completed_instruction();
    if (history_after_duplicate.valid != committed_history.valid ||
        history_after_duplicate.successor_pc != committed_history.successor_pc ||
        history_after_duplicate.gpr_write_mask != committed_history.gpr_write_mask ||
        history_after_duplicate.destination_register !=
            committed_history.destination_register ||
        history_after_duplicate.writeback_pending !=
            committed_history.writeback_pending)
        return false;

    if (deferred.pc() != synchronous.pc() ||
        deferred.next_pc() != synchronous.next_pc() ||
        deferred.in_delay_slot() != synchronous.in_delay_slot() ||
        deferred.has_pending_load() != synchronous.has_pending_load() ||
        deferred.pending_load_register() != synchronous.pending_load_register() ||
        deferred.pending_load_value() != synchronous.pending_load_value())
        return false;
    for (std::uint32_t reg = 0U; reg < 32U; ++reg) {
        if (deferred.read_gpr(reg) != synchronous.read_gpr(reg))
            return false;
    }
    return true;
}

} // namespace

auto test_cpu_internal_memory_load_execution() -> bool {
    using namespace nemesis::mips;

    constexpr std::uint32_t pc = 0x80001004U;
    constexpr std::uint32_t next_pc = 0x80002000U;
    constexpr std::uint32_t address = 0x80000100U;
    constexpr std::uint32_t raw = 0x80220000U;

    DecodedInstruction decoded{};
    decoded.raw = raw;
    decoded.operation = Operation::lb;
    decoded.rs = 1U;
    decoded.rt = 2U;
    decoded.immediate = 0;

    CpuInternalMemoryLoadExecutionRequest request{};
    request.instruction = decoded;
    request.instruction_pc = pc;
    request.next_pc = next_pc;
    request.in_delay_slot = true;
    request.rs_value = address;
    request.rt_value = 0xAABBCCDDU;
    request.architectural = {
        pc, raw, address, request.rt_value, 2U, 1U, false,
        next_pc, 0x55667788U, 3U, true, true
    };
    request.internal = {
        address, 1U, CpuInternalMemoryRegion::main_ram
    };

    CpuInternalMemoryLoadExecutionState state{};
    if (!begin_cpu_internal_memory_load_execution(request, state) ||
        !cpu_internal_memory_load_execution_is_coherent(state) ||
        state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        state.instruction.sample_valid)
        return false;

    // The coordinator must reject malformed nested transaction metadata,
    // even when its own instruction phase still looks like a valid wait.
    auto corrupt_sample_flag = state;
    corrupt_sample_flag.memory.sample_valid = true;
    auto corrupt_unsampled_value = state;
    corrupt_unsampled_value.memory.sampled_value = 0x12345678U;
    auto corrupt_source_snapshot = state;
    corrupt_source_snapshot.instruction.rs_value += 4U;
    auto corrupt_immediate = state;
    corrupt_immediate.instruction.instruction.immediate = 4;
    if (cpu_internal_memory_load_execution_is_coherent(corrupt_sample_flag) ||
        cpu_internal_memory_load_execution_is_coherent(corrupt_unsampled_value) ||
        cpu_internal_memory_load_execution_is_coherent(corrupt_source_snapshot) ||
        cpu_internal_memory_load_execution_is_coherent(corrupt_immediate))
        return false;

    // An absent prior load must carry the canonical cleared metadata;
    // stale register/value fields would make guarded CPU retirement ambiguous.
    auto stale_pending_register = state;
    stale_pending_register.architectural_request.pending_load_valid = false;
    auto stale_pending_value = state;
    stale_pending_value.architectural_request.pending_load_valid = false;
    stale_pending_value.architectural_request.pending_load_register = 0U;
    stale_pending_value.architectural_request.pending_load_value = 0x12345678U;
    if (cpu_internal_memory_load_execution_is_coherent(stale_pending_register) ||
        cpu_internal_memory_load_execution_is_coherent(stale_pending_value))
        return false;

    auto malformed_pending_request = request;
    malformed_pending_request.architectural.pending_load_valid = false;
    CpuInternalMemoryLoadExecutionState rejected_pending_state{};
    if (begin_cpu_internal_memory_load_execution(
            malformed_pending_request, rejected_pending_state) ||
        rejected_pending_state.instruction.phase !=
            CpuInstructionContinuationPhase::idle)
        return false;

    LoadProbe probe{};
    probe.value = 0x80U;
    LoadBus bus{};
    LoadCpu cpu{};
    CpuSharedClockScheduler scheduler{};
    const auto synchronize = []() noexcept {};

    // First call is denied by DMA: the instruction remains suspended and
    // exactly one shared cycle is advanced. No architectural result exists.
    if (step_cpu_internal_memory_load_execution(
            &probe, grant_load, prepare_load, read_load, state,
            bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::waiting ||
        state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        state.instruction.sample_valid || state.instruction.result_valid ||
        state.memory.phase != CpuInternalMemoryPhase::waiting ||
        probe.prepares != 1U || probe.grants != 1U || probe.reads != 0U ||
        scheduler.ledger().total_cycles != 1U ||
        bus.cycles != 1U || cpu.hilo_cycles != 1U ||
        !cpu_internal_memory_load_execution_is_coherent(state))
        return false;

    // A result cannot be consumed while the transaction is still waiting.
    // Rejection must preserve both the caller's output and the continuation.
    CpuInternalMemoryLoadExecutionResult premature_result{
        0x11111111U, 0x22222222U, 0x33333333U, 0x44444444U,
        0x55555555U, 0x66666666U, 0x77777777U, 8U, 9U, true, true
    };
    if (retire_cpu_internal_memory_load_execution(state) ||
        state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        state.memory.phase != CpuInternalMemoryPhase::waiting ||
        consume_cpu_internal_memory_load_execution(premature_result, state) ||
        premature_result.instruction_pc != 0x11111111U ||
        premature_result.instruction_word != 0x22222222U ||
        premature_result.effective_address != 0x33333333U ||
        premature_result.sampled_value != 0x44444444U ||
        premature_result.result_value != 0x55555555U ||
        premature_result.next_pc != 0x66666666U ||
        premature_result.pending_load_value != 0x77777777U ||
        premature_result.destination_register != 8U ||
        premature_result.pending_load_register != 9U ||
        !premature_result.in_delay_slot || !premature_result.pending_load_valid ||
        state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        state.memory.phase != CpuInternalMemoryPhase::waiting ||
        state.instruction.sample_valid ||
        !cpu_internal_memory_load_execution_is_coherent(state))
        return false;

    // A synchronous exception can discard a request while it is still
    // waiting for RAM. Cancellation must not fabricate a sample or alter the
    // original continuation used by the normal resume path.
    auto cancelled_waiting_state = state;
    if (!cancel_unstarted_cpu_internal_memory_load_execution(
            cancelled_waiting_state) ||
        cancelled_waiting_state.instruction.phase !=
            CpuInstructionContinuationPhase::idle ||
        cancelled_waiting_state.memory.phase != CpuInternalMemoryPhase::idle ||
        !cpu_internal_memory_load_execution_is_coherent(state))
        return false;

    // A read-ordering preparation may make partial write-buffer progress
    // before failing. The transaction must remain ungranted and retry the
    // preparation, without sampling memory or advancing the shared clock.
    CpuInternalMemoryLoadExecutionState preparation_retry_state{};
    if (!begin_cpu_internal_memory_load_execution(request, preparation_retry_state))
        return false;
    LoadProbe preparation_probe{};
    LoadBus preparation_bus{};
    LoadCpu preparation_cpu{};
    CpuSharedClockScheduler preparation_scheduler{};
    preparation_probe.prepare_succeeds = false;
    if (step_cpu_internal_memory_load_execution(
            &preparation_probe, grant_load, prepare_load, read_load,
            preparation_retry_state, preparation_bus, preparation_cpu,
            preparation_scheduler, synchronize) !=
            CpuInternalMemoryStepResult::preparation_failed ||
        preparation_retry_state.instruction.phase !=
            CpuInstructionContinuationPhase::suspended ||
        preparation_retry_state.memory.phase != CpuInternalMemoryPhase::issued ||
        preparation_retry_state.memory.read_ordering_prepared ||
        preparation_probe.prepares != 1U || preparation_probe.grants != 0U ||
        preparation_probe.reads != 0U ||
        preparation_scheduler.ledger().total_cycles != 0U ||
        preparation_bus.cycles != 0U || preparation_cpu.hilo_cycles != 0U ||
        !cpu_internal_memory_load_execution_is_coherent(preparation_retry_state))
        return false;

    preparation_probe.prepare_succeeds = true;
    if (step_cpu_internal_memory_load_execution(
            &preparation_probe, grant_load, prepare_load, read_load,
            preparation_retry_state, preparation_bus, preparation_cpu,
            preparation_scheduler, synchronize) !=
            CpuInternalMemoryStepResult::waiting ||
        preparation_retry_state.memory.phase != CpuInternalMemoryPhase::waiting ||
        !preparation_retry_state.memory.read_ordering_prepared ||
        preparation_probe.prepares != 2U || preparation_probe.grants != 1U ||
        preparation_probe.reads != 0U ||
        preparation_scheduler.ledger().total_cycles != 1U ||
        preparation_bus.cycles != 1U || preparation_cpu.hilo_cycles != 1U ||
        !cpu_internal_memory_load_execution_is_coherent(preparation_retry_state) ||
        !cancel_unstarted_cpu_internal_memory_load_execution(preparation_retry_state))
        return false;

    // Once DMA grants the bus, a side-effect-free RAM reader failure
    // leaves the transaction granted and retryable. It must not re-run
    // W-buffer preparation, query arbitration again, or advance clocks.
    probe.grant = true;
    probe.reader_succeeds = false;
    if (step_cpu_internal_memory_load_execution(
            &probe, grant_load, prepare_load, read_load, state,
            bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::sample_failed ||
        state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        state.instruction.sample_valid || state.instruction.result_valid ||
        state.memory.phase != CpuInternalMemoryPhase::granted ||
        state.memory.sampled_value != 0U || state.memory.sample_valid ||
        probe.prepares != 1U || probe.grants != 2U || probe.reads != 1U ||
        scheduler.ledger().total_cycles != 1U ||
        !cpu_internal_memory_load_execution_is_coherent(state))
        return false;

    // Retry the same granted transaction. The original decoded instruction,
    // branch-delay metadata and destination snapshot survive unchanged.
    probe.reader_succeeds = true;
    if (step_cpu_internal_memory_load_execution(
            &probe, grant_load, prepare_load, read_load, state,
            bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::completed ||
        state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        !state.instruction.sample_valid ||
        state.instruction.sampled_value != 0x80U ||
        probe.prepares != 1U || probe.grants != 2U || probe.reads != 2U ||
        scheduler.ledger().total_cycles != 1U ||
        !cpu_internal_memory_load_execution_is_coherent(state))
        return false;

    // Once the memory read has sampled, cancellation is forbidden: the
    // captured value must survive until its normal architectural retirement.
    auto sampled_cancellation_attempt = state;
    if (cancel_unstarted_cpu_internal_memory_load_execution(
            sampled_cancellation_attempt) ||
        sampled_cancellation_attempt.instruction.phase !=
            CpuInstructionContinuationPhase::suspended ||
        !sampled_cancellation_attempt.instruction.sample_valid ||
        sampled_cancellation_attempt.instruction.sampled_value != 0x80U ||
        sampled_cancellation_attempt.memory.phase !=
            CpuInternalMemoryPhase::completed ||
        !cpu_internal_memory_load_execution_is_coherent(
            sampled_cancellation_attempt))
        return false;

    // Signed-byte extension is the same pure transform used by the
    // synchronous interpreter. Completion does not re-read memory.
    if (!complete_cpu_internal_memory_load_execution(state) ||
        state.instruction.phase !=
            CpuInstructionContinuationPhase::ready_to_resume ||
        state.instruction.result_value != 0xFFFFFF80U ||
        probe.reads != 2U ||
        !cpu_internal_memory_load_execution_is_coherent(state))
        return false;

    auto ready_cancellation_attempt = state;
    if (cancel_unstarted_cpu_internal_memory_load_execution(
            ready_cancellation_attempt) ||
        ready_cancellation_attempt.instruction.phase !=
            CpuInstructionContinuationPhase::ready_to_resume ||
        !ready_cancellation_attempt.instruction.sample_valid ||
        !ready_cancellation_attempt.instruction.result_valid ||
        ready_cancellation_attempt.instruction.result_value != 0xFFFFFF80U ||
        !cpu_internal_memory_load_execution_is_coherent(
            ready_cancellation_attempt))
        return false;

    CpuInternalMemoryLoadExecutionResult result{};
    if (!consume_cpu_internal_memory_load_execution(result, state) ||
        result.instruction_pc != pc || result.instruction_word != raw ||
        result.effective_address != address ||
        result.sampled_value != 0x80U ||
        result.result_value != 0xFFFFFF80U ||
        result.next_pc != next_pc || !result.in_delay_slot ||
        !result.pending_load_valid ||
        result.pending_load_register != 3U ||
        result.pending_load_value != 0x55667788U ||
        result.destination_register != 2U ||
        probe.reads != 2U ||
        !cpu_internal_memory_load_execution_is_coherent(state))
        return false;

    // A consumed result cannot be delivered twice. A rejected duplicate
    // consume must not overwrite the caller's output or alter the staged state.
    result = {
        0x11111111U, 0x22222222U, 0x33333333U, 0x44444444U,
        0x55555555U, 0x66666666U, 0x77777777U, 8U, 9U, true, true
    };
    if (consume_cpu_internal_memory_load_execution(result, state) ||
        result.instruction_pc != 0x11111111U ||
        result.instruction_word != 0x22222222U ||
        result.effective_address != 0x33333333U ||
        result.sampled_value != 0x44444444U ||
        result.result_value != 0x55555555U ||
        result.next_pc != 0x66666666U ||
        result.pending_load_value != 0x77777777U ||
        result.destination_register != 8U ||
        result.pending_load_register != 9U ||
        !result.in_delay_slot || !result.pending_load_valid ||
        !state.result_consumed ||
        state.instruction.phase !=
            CpuInstructionContinuationPhase::ready_to_resume ||
        !cpu_internal_memory_load_execution_is_coherent(state) ||
        !retire_cpu_internal_memory_load_execution(state) ||
        state.instruction.phase != CpuInstructionContinuationPhase::idle ||
        state.memory.phase != CpuInternalMemoryPhase::idle)
        return false;

    // LWR uses an aligned internal word read while retaining the original
    // effective address and old rt value for the merge operation.
    decoded = {};
    decoded.raw = 0x98420000U;
    decoded.operation = Operation::lwr;
    decoded.rs = 1U;
    decoded.rt = 2U;
    decoded.immediate = 3;
    request = {};
    request.instruction = decoded;
    request.instruction_pc = 0x80003000U;
    request.next_pc = 0x80003004U;
    request.rs_value = 0x9F800080U;
    request.rt_value = 0x11223344U;
    request.architectural = {
        request.instruction_pc, decoded.raw, 0x9F800083U,
        request.rt_value, 2U, 4U, true, request.next_pc,
        0U, 0U, false, false
    };
    request.internal = {
        0x9F800080U, 4U, CpuInternalMemoryRegion::scratchpad
    };
    if (!begin_cpu_internal_memory_load_execution(request, state))
        return false;
    probe = {};
    probe.value = 0xAABBCCDDU;
    if (step_cpu_internal_memory_load_execution(
            &probe, grant_load, prepare_load, read_load, state,
            bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::completed ||
        probe.grants != 0U || probe.reads != 1U ||
        !complete_cpu_internal_memory_load_execution(state) ||
        state.instruction.result_value != 0x112233AAU ||
        !consume_cpu_internal_memory_load_execution(result, state) ||
        result.effective_address != 0x9F800083U ||
        result.sampled_value != 0xAABBCCDDU ||
        result.result_value != 0x112233AAU ||
        !retire_cpu_internal_memory_load_execution(state))
        return false;

    // A not-yet-sampled request can be cancelled without fabricating a read.
    if (!begin_cpu_internal_memory_load_execution(
            CpuInternalMemoryLoadExecutionRequest{
                decoded, 0x80004000U, 0x80004004U, false,
                0x9F800080U, 0x11223344U,
                CpuMemoryLoadRequest{
                    0x80004000U, decoded.raw, 0x9F800083U,
                    0x11223344U, 2U, 4U, true, 0x80004004U,
                    0U, 0U, false, false},
                CpuInternalMemoryRequest{
                    0x9F800080U, 4U, CpuInternalMemoryRegion::scratchpad}},
            state) ||
        !cancel_unstarted_cpu_internal_memory_load_execution(state) ||
        state.instruction.phase != CpuInstructionContinuationPhase::idle ||
        state.memory.phase != CpuInternalMemoryPhase::idle)
        return false;

    // Exercise the composed instruction continuation against the live
    // PSX DMA controller. The load remains suspended over six caller returns,
    // then samples once when the controller grants the RAM bus.
    {
        PsxBus live_bus{};
        CpuState live_cpu{};
        CpuSharedClockScheduler live_scheduler{};
        LiveLoadProbe live_probe{&live_bus, &live_cpu, &live_scheduler};
        constexpr std::uint32_t ram_address = 0x80000180U;
        constexpr std::uint32_t expected_value = 0xD00DFEEDU;
        constexpr std::uint32_t dma_madr = 0x1F8010E0U;
        constexpr std::uint32_t dma_bcr = 0x1F8010E4U;
        constexpr std::uint32_t dma_chcr = 0x1F8010E8U;
        constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
        constexpr std::uint32_t dma_dicr = 0x1F8010F4U;
        constexpr std::uint32_t irq_mask = 0x1F801074U;
        constexpr std::uint32_t otc_destination = 0x00003400U;
        if (live_bus.write32(ram_address, expected_value) !=
                MemoryAccess::success ||
            live_bus.write32(dma_madr, otc_destination) != MemoryAccess::success ||
            live_bus.write32(dma_bcr, 3U) != MemoryAccess::success ||
            live_bus.write32(dma_dicr, (1U << 22U) | (1U << 23U)) !=
                MemoryAccess::success ||
            live_bus.write16(irq_mask, static_cast<std::uint16_t>(1U << 3U)) !=
                MemoryAccess::success ||
            live_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success ||
            live_bus.write32(dma_dpcr, 0x08000000U) != MemoryAccess::success ||
            live_bus.cpu_bus_available())
            return false;

        // Enable the CPU's PSX IRQ input. The DMA interrupt is expected to
        // arrive during the suspended load, but may be taken only at the
        // following instruction boundary.
        // Model the load as a branch-delay-slot instruction. Its captured
        // next_pc is the branch target, which must become the next interrupt
        // boundary after the load retires.
        live_cpu.set_pc(0x80006004U);
        live_cpu.set_next_pc(0x80006100U);
        live_cpu.set_in_delay_slot(true);
        live_cpu.write_cop0(12U, (1U << 10U) | 1U);
        live_cpu.write_gpr(1U, ram_address);
        live_cpu.write_gpr(2U, 0x12345678U);
        constexpr std::uint32_t prior_load_value = 0xA1B2C3D4U;
        constexpr std::uint32_t prior_load_register = 7U;
        live_cpu.schedule_load(prior_load_register, prior_load_value);
        if (live_bus.write32(0x80006100U, 0U) != MemoryAccess::success)
            return false;

        DecodedInstruction live_instruction{};
        live_instruction.raw = 0x8C220000U;
        live_instruction.operation = Operation::lw;
        live_instruction.rs = 1U;
        live_instruction.rt = 2U;
        CpuInternalMemoryLoadExecutionRequest live_request{};
        live_request.instruction = live_instruction;
        live_request.instruction_pc = 0x80006004U;
        live_request.next_pc = 0x80006100U;
        live_request.in_delay_slot = true;
        live_request.rs_value = ram_address;
        live_request.rt_value = 0x12345678U;
        live_request.architectural = {
            live_request.instruction_pc, live_instruction.raw, ram_address,
            live_request.rt_value, 2U, 4U, false,
            live_request.next_pc, prior_load_value,
            static_cast<std::uint8_t>(prior_load_register), true, true
        };
        live_request.internal = {
            ram_address, 4U, CpuInternalMemoryRegion::main_ram
        };
        CpuInternalMemoryLoadExecutionState live_state{};
        if (!begin_cpu_internal_memory_load_execution(
                live_request, live_state))
            return false;

        // A suspended memory continuation must not advance, clear, or
        // overwrite the observer's stage snapshot. Only successful guarded
        // retirement may publish the completed-instruction history.
        auto& pipeline = live_cpu.cpu_pipeline_state();
        for (std::size_t index = 0U;
             index < cpu_pipeline_stage_count; ++index) {
            auto& latch = pipeline.stages()[index];
            latch.valid = true;
            latch.instruction_pc =
                0x80007000U + static_cast<std::uint32_t>(index * 4U);
            latch.instruction = 0x24080001U +
                static_cast<std::uint32_t>(index);
            latch.source_value_1 = 0x11110000U +
                static_cast<std::uint32_t>(index);
            latch.writeback_value = 0xAAAA0000U +
                static_cast<std::uint32_t>(index);
        }
        auto& fetch_snapshot = pipeline.fetch_result();
        fetch_snapshot.valid = true;
        fetch_snapshot.instruction_pc = live_request.instruction_pc;
        fetch_snapshot.instruction_word = live_instruction.raw;
        fetch_snapshot.elapsed_cycles = 1U;
        const auto fetch_snapshot_before_wait = fetch_snapshot;
        auto& previous_history = pipeline.last_completed_instruction();
        previous_history.valid = true;
        previous_history.successor_pc = 0x80007004U;
        previous_history.gpr_write_mask = 1U << 9U;
        previous_history.destination_register = 9U;
        previous_history.writeback_pending = false;
        const auto stages_before_wait = pipeline.stages();
        const auto history_before_wait = previous_history;

        const auto synchronize_live_irq = [&]() noexcept {
            constexpr std::size_t cause_register = 13U;
            constexpr std::uint32_t cause_ip2 = 1U << 10U;
            auto cause = live_cpu.read_cop0(cause_register);
            if (live_bus.interrupts().pending()) cause |= cause_ip2;
            else cause &= ~cause_ip2;
            live_cpu.write_cop0(cause_register, cause);
        };

        std::uint32_t wait_steps = 0U;
        auto live_step = CpuInternalMemoryStepResult::waiting;
        while (live_step == CpuInternalMemoryStepResult::waiting &&
               wait_steps < 12U) {
            live_step = step_cpu_internal_memory_load_execution(
                &live_probe, live_grant_load, live_prepare_load, live_read_load,
                live_state, live_bus, live_cpu, live_scheduler,
                synchronize_live_irq);
            if (live_step == CpuInternalMemoryStepResult::waiting)
                ++wait_steps;
        }
        if (pipeline.stages() != stages_before_wait ||
            pipeline.fetch_result() != fetch_snapshot_before_wait ||
            pipeline.last_completed_instruction().valid != history_before_wait.valid ||
            pipeline.last_completed_instruction().successor_pc !=
                history_before_wait.successor_pc ||
            pipeline.last_completed_instruction().gpr_write_mask !=
                history_before_wait.gpr_write_mask ||
            pipeline.last_completed_instruction().destination_register !=
                history_before_wait.destination_register ||
            pipeline.last_completed_instruction().writeback_pending !=
                history_before_wait.writeback_pending ||
            live_step != CpuInternalMemoryStepResult::completed ||
            wait_steps != 6U || live_probe.prepares != 1U ||
            live_probe.grants != 7U || live_probe.reads != 1U ||
            live_scheduler.ledger().total_cycles != 6U ||
            live_scheduler.ledger().bus_cycles != 6U ||
            live_scheduler.ledger().hilo_cycles != 6U ||
            live_scheduler.ledger().irq_sync_points != 6U ||
            !cpu_internal_memory_load_execution_is_coherent(live_state))
            return false;

        // Once sampling succeeds, cancellation is no longer legal. The
        // sampled instruction must retire once; an IRQ is handled at the
        // next ordinary instruction boundary rather than replaying the read.
        if (cancel_unstarted_cpu_internal_memory_load_execution(live_state) ||
            !cpu_internal_memory_load_execution_is_coherent(live_state) ||
            !complete_cpu_internal_memory_load_execution(live_state))
            return false;

        CpuInternalMemoryLoadExecutionResult live_result{};
        std::uint32_t otc_word = 0U;
        if (!commit_cpu_internal_memory_load_execution(
                live_cpu, live_result, live_state) ||
            pipeline.stages() != stages_before_wait ||
            pipeline.fetch_result() != fetch_snapshot_before_wait ||
            !pipeline.last_completed_instruction().valid ||
            pipeline.last_completed_instruction().successor_pc !=
                live_request.next_pc ||
            pipeline.last_completed_instruction().gpr_write_mask != (1U << 2U) ||
            pipeline.last_completed_instruction().destination_register != 2U ||
            !pipeline.last_completed_instruction().writeback_pending ||
            live_result.result_value != expected_value ||
            live_result.sampled_value != expected_value ||
            live_result.instruction_pc != live_request.instruction_pc ||
            live_probe.reads != 1U ||
            !interrupt_pending(live_cpu) ||
            live_bus.read32(otc_destination, otc_word) != MemoryAccess::success ||
            otc_word != otc_destination - 4U ||
            live_state.instruction.phase != CpuInstructionContinuationPhase::idle)
            return false;

        // Probe the actual successor on an isolated CPU snapshot with CPU
        // interrupts masked. The original live_cpu remains untouched for the
        // interrupt-boundary comparison below.
        constexpr std::uint32_t consumer_instruction = 0x00402021U; // ADDU r4,r2,r0
        if (live_bus.write32(0x80006100U, consumer_instruction) !=
            MemoryAccess::success)
            return false;
        CpuState consumer_cpu = live_cpu;
        consumer_cpu.write_cop0(12U, consumer_cpu.read_cop0(12U) & ~1U);
        if (step_instruction(consumer_cpu, live_bus) != StepResult::executed)
            return false;
        const auto& consumer_latch = consumer_cpu.cpu_pipeline_state().stage(
            CpuPipelineStage::decode);
        if (!consumer_latch.valid ||
            !consumer_latch.raw_dependency ||
            !consumer_latch.raw_dependency_from_pending_load ||
            consumer_latch.raw_dependency_register_mask != (1U << 2U) ||
            consumer_cpu.read_gpr(4U) != 0x12345678U ||
            consumer_cpu.read_gpr(2U) != expected_value)
            return false;

        // The DMA IRQ became pending while the load was suspended. The load
        // still retires once; the interrupt is recognized before the next
        // instruction, with EPC pointing at that next instruction.
        PsxBus synchronous_bus{};
        CpuState synchronous_cpu{};
        synchronous_cpu.set_pc(0x80006004U);
        synchronous_cpu.set_next_pc(0x80006100U);
        synchronous_cpu.set_in_delay_slot(true);
        synchronous_cpu.write_cop0(12U, (1U << 10U) | 1U);
        synchronous_cpu.write_cop0(13U, 1U << 10U);
        synchronous_cpu.write_gpr(1U, ram_address);
        synchronous_cpu.write_gpr(2U, 0x12345678U);
        synchronous_cpu.schedule_load(prior_load_register, prior_load_value);
        if (synchronous_bus.write32(0x80006100U, 0U) != MemoryAccess::success ||
            execute_instruction(synchronous_cpu, live_instruction, synchronous_bus) !=
                StepResult::executed)
            return false;
        // Raise the same DMA IRQ through the reference bus controller.
        // This lets step_instruction perform its normal Cause.IP2
        // synchronization instead of relying on a synthetic COP0-only bit.
        synchronous_bus.interrupts().request(1U << 3U);
        synchronous_bus.interrupts().write_mask(1U << 3U);
        if (step_instruction(synchronous_cpu, synchronous_bus) !=
            StepResult::exception_taken)
            return false;

        if (step_instruction(live_cpu, live_bus) != StepResult::exception_taken ||
            live_cpu.read_cop0(14U) != 0x80006100U ||
            (live_cpu.read_cop0(13U) & 0x7CU) != 0U ||
            (live_cpu.read_cop0(13U) & (1U << 31U)) != 0U ||
            live_cpu.pc() != 0x80000080U ||
            live_cpu.next_pc() != 0x80000084U ||
            live_cpu.in_delay_slot() ||
            live_cpu.has_pending_load() ||
            live_cpu.read_gpr(prior_load_register) != prior_load_value ||
            live_cpu.read_gpr(2U) != 0x12345678U ||
            (live_cpu.read_cop0(12U) & 0x3FU) != 0x04U)
            return false;

        if (synchronous_cpu.pc() != live_cpu.pc() ||
            synchronous_cpu.next_pc() != live_cpu.next_pc() ||
            synchronous_cpu.in_delay_slot() != live_cpu.in_delay_slot() ||
            synchronous_cpu.has_pending_load() != live_cpu.has_pending_load() ||
            synchronous_cpu.read_cop0(12U) != live_cpu.read_cop0(12U) ||
            synchronous_cpu.read_cop0(13U) != live_cpu.read_cop0(13U) ||
            synchronous_cpu.read_cop0(14U) != live_cpu.read_cop0(14U))
            return false;
        for (std::uint32_t reg = 0U; reg < 32U; ++reg) {
            if (synchronous_cpu.read_gpr(reg) != live_cpu.read_gpr(reg))
                return false;
        }
    }

    // Repeat the suspended-load boundary test with Timer 0 as the IRQ
    // source. DMA owns the RAM bus, but its shared cycles must advance the
    // timer and synchronize IRQ4 before the load is allowed to retire.
    {
        PsxBus live_bus{};
        CpuState live_cpu{};
        CpuSharedClockScheduler live_scheduler{};
        LiveLoadProbe live_probe{&live_bus, &live_cpu, &live_scheduler};
        constexpr std::uint32_t ram_address = 0x800001C0U;
        constexpr std::uint32_t expected_value = 0x71A2B3C4U;
        constexpr std::uint32_t timer0 = 0x1F801100U;
        constexpr std::uint32_t dma_madr = 0x1F8010E0U;
        constexpr std::uint32_t dma_bcr = 0x1F8010E4U;
        constexpr std::uint32_t dma_chcr = 0x1F8010E8U;
        constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
        constexpr std::uint32_t irq_mask = 0x1F801074U;
        constexpr std::uint32_t otc_destination = 0x00003600U;
        constexpr std::uint32_t timer_irq = 1U << 4U;

        PsxBus reference_bus{};
        if (reference_bus.write16(timer0 + 8U, 3U) != MemoryAccess::success ||
            reference_bus.write16(timer0 + 4U,
                TimerController::mode_reset_at_target |
                TimerController::mode_irq_target |
                TimerController::mode_irq_repeat) != MemoryAccess::success ||
            reference_bus.write16(irq_mask,
                static_cast<std::uint16_t>(timer_irq)) != MemoryAccess::success)
            return false;
        reference_bus.advance_cpu_cycles(6U);

        if (live_bus.write32(ram_address, expected_value) !=
                MemoryAccess::success ||
            live_bus.write16(timer0 + 8U, 3U) != MemoryAccess::success ||
            live_bus.write16(timer0 + 4U,
                TimerController::mode_reset_at_target |
                TimerController::mode_irq_target |
                TimerController::mode_irq_repeat) != MemoryAccess::success ||
            live_bus.write16(irq_mask, static_cast<std::uint16_t>(timer_irq)) !=
                MemoryAccess::success ||
            live_bus.write32(dma_madr, otc_destination) != MemoryAccess::success ||
            live_bus.write32(dma_bcr, 3U) != MemoryAccess::success ||
            live_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success ||
            live_bus.write32(dma_dpcr, 0x08000000U) != MemoryAccess::success ||
            live_bus.cpu_bus_available())
            return false;

        live_cpu.set_pc(0x80007000U);
        live_cpu.set_next_pc(0x80007004U);
        live_cpu.write_cop0(12U, (1U << 10U) | 1U);
        live_cpu.write_gpr(1U, ram_address);
        live_cpu.write_gpr(2U, 0xCAFEBABEU);
        if (live_bus.write32(0x80007004U, 0U) != MemoryAccess::success)
            return false;

        DecodedInstruction instruction{};
        instruction.raw = 0x8C220000U;
        instruction.operation = Operation::lw;
        instruction.rs = 1U;
        instruction.rt = 2U;
        CpuInternalMemoryLoadExecutionRequest request{};
        request.instruction = instruction;
        request.instruction_pc = 0x80007000U;
        request.next_pc = 0x80007004U;
        request.rs_value = ram_address;
        request.rt_value = 0xCAFEBABEU;
        request.architectural = {
            request.instruction_pc, instruction.raw, ram_address,
            request.rt_value, 2U, 4U, false,
            request.next_pc, 0U, 0U, false, false
        };
        request.internal = {
            ram_address, 4U, CpuInternalMemoryRegion::main_ram
        };
        CpuInternalMemoryLoadExecutionState state{};
        if (!begin_cpu_internal_memory_load_execution(request, state))
            return false;

        const auto synchronize_irq = [&]() noexcept {
            auto cause = live_cpu.read_cop0(13U);
            if (live_bus.interrupts().pending()) cause |= (1U << 10U);
            else cause &= ~(1U << 10U);
            live_cpu.write_cop0(13U, cause);
        };
        std::uint32_t waits = 0U;
        auto step = CpuInternalMemoryStepResult::waiting;
        while (step == CpuInternalMemoryStepResult::waiting && waits < 12U) {
            step = step_cpu_internal_memory_load_execution(
                &live_probe, live_grant_load, live_prepare_load, live_read_load,
                state, live_bus, live_cpu, live_scheduler, synchronize_irq);
            if (step == CpuInternalMemoryStepResult::waiting) ++waits;
        }

        std::uint16_t timer_counter = 0U;
        if (step != CpuInternalMemoryStepResult::completed || waits != 6U ||
            live_probe.prepares != 1U || live_probe.grants != 7U ||
            live_probe.reads != 1U ||
            live_scheduler.ledger().total_cycles != 6U ||
            (live_bus.interrupts().status() & timer_irq) == 0U ||
            !interrupt_pending(live_cpu) ||
            live_bus.read16(timer0, timer_counter) != MemoryAccess::success ||
            timer_counter != 0U ||
            reference_bus.interrupts().status() !=
                live_bus.interrupts().status() ||
            reference_bus.interrupts().pending() !=
                live_bus.interrupts().pending() ||
            reference_bus.read16(timer0, timer_counter) != MemoryAccess::success ||
            timer_counter != 0U ||
            !complete_cpu_internal_memory_load_execution(state))
            return false;

        CpuInternalMemoryLoadExecutionResult result{};
        if (!commit_cpu_internal_memory_load_execution(live_cpu, result, state) ||
            result.result_value != expected_value ||
            result.sampled_value != expected_value ||
            state.instruction.phase != CpuInstructionContinuationPhase::idle ||
            step_instruction(live_cpu, live_bus) != StepResult::exception_taken ||
            live_cpu.read_cop0(14U) != 0x80007004U ||
            (live_cpu.read_cop0(13U) & 0x7CU) != 0U ||
            (live_cpu.read_cop0(13U) & (1U << 31U)) != 0U ||
            live_cpu.pc() != 0x80000080U ||
            live_cpu.next_pc() != 0x80000084U ||
            live_cpu.in_delay_slot() ||
            (live_cpu.read_cop0(12U) & 0x3FU) != 0x04U)
            return false;
    }

    // An IRQ that arrives after the memory sample but before guarded
    // architectural retirement must not replay or discard the sampled load.
    // It is recognized at the next ordinary instruction boundary, matching
    // the synchronous interpreter's architectural result.
    {
        PsxBus deferred_bus{};
        PsxBus synchronous_bus{};
        CpuState deferred_cpu{};
        CpuState synchronous_cpu{};
        CpuSharedClockScheduler deferred_scheduler{};
        constexpr std::uint32_t ram_address = 0x80000240U;
        constexpr std::uint32_t expected_value = 0xC001D00DU;
        constexpr std::uint32_t instruction_pc = 0x80009000U;
        constexpr std::uint32_t successor_pc = 0x80009004U;
        constexpr std::uint32_t irq_line = 1U << 3U;
        constexpr std::uint32_t irq_mask = 0x1F801074U;
        if (deferred_bus.write32(ram_address, expected_value) !=
                MemoryAccess::success ||
            synchronous_bus.write32(ram_address, expected_value) !=
                MemoryAccess::success ||
            deferred_bus.write16(irq_mask,
                static_cast<std::uint16_t>(irq_line)) != MemoryAccess::success ||
            synchronous_bus.write16(irq_mask,
                static_cast<std::uint16_t>(irq_line)) != MemoryAccess::success)
            return false;

        for (auto* cpu : {&deferred_cpu, &synchronous_cpu}) {
            cpu->set_pc(instruction_pc);
            cpu->set_next_pc(successor_pc);
            cpu->write_cop0(12U, (1U << 10U) | 1U);
            cpu->write_gpr(1U, ram_address);
            cpu->write_gpr(2U, 0x12345678U);
        }
        DecodedInstruction instruction{};
        instruction.raw = 0x8C220000U;
        instruction.operation = Operation::lw;
        instruction.rs = 1U;
        instruction.rt = 2U;
        CpuInternalMemoryLoadExecutionRequest request{};
        request.instruction = instruction;
        request.instruction_pc = instruction_pc;
        request.next_pc = successor_pc;
        request.rs_value = ram_address;
        request.rt_value = 0x12345678U;
        request.architectural = {
            instruction_pc, instruction.raw, ram_address, request.rt_value,
            2U, 4U, false, successor_pc, 0U, 0U, false, false
        };
        request.internal = {
            ram_address, 4U, CpuInternalMemoryRegion::main_ram
        };
        CpuInternalMemoryLoadExecutionState continuation{};
        if (!begin_cpu_internal_memory_load_execution(request, continuation))
            return false;
        LiveLoadProbe probe{&deferred_bus, &deferred_cpu, &deferred_scheduler};
        const auto synchronize_irq = [&]() noexcept {
            auto cause = deferred_cpu.read_cop0(13U);
            if (deferred_bus.interrupts().pending()) cause |= (1U << 10U);
            else cause &= ~(1U << 10U);
            deferred_cpu.write_cop0(13U, cause);
        };
        if (step_cpu_internal_memory_load_execution(
                &probe, live_grant_load, live_prepare_load, live_read_load,
                continuation, deferred_bus, deferred_cpu, deferred_scheduler,
                synchronize_irq) != CpuInternalMemoryStepResult::completed ||
            !continuation.instruction.sample_valid ||
            continuation.instruction.sampled_value != expected_value ||
            probe.reads != 1U ||
            !complete_cpu_internal_memory_load_execution(continuation))
            return false;

        // Inject the interrupt strictly after the sample has been captured.
        deferred_bus.interrupts().request(irq_line);
        deferred_bus.interrupts().write_mask(irq_line);
        synchronous_bus.interrupts().request(irq_line);
        synchronous_bus.interrupts().write_mask(irq_line);
        CpuInternalMemoryLoadExecutionResult deferred_result{
            0xAAAAAAAAU, 0xBBBBBBBBU, 0xCCCCCCCCU, 0xDDDDDDDDU,
            0xEEEEEEEEU, 0xFFFFFFFFU, 0x12345678U, 9U, 10U, true, true
        };
        // A live-state conflict must not consume the captured sample or
        // overwrite the caller's output. The pending IRQ remains asserted
        // while the caller restores the instruction's source snapshot.
        deferred_cpu.write_gpr(1U, ram_address + 4U);
        if (commit_cpu_internal_memory_load_execution(
                deferred_cpu, deferred_result, continuation) ||
            !cpu_internal_memory_load_execution_is_coherent(continuation) ||
            continuation.instruction.phase !=
                CpuInstructionContinuationPhase::ready_to_resume ||
            !continuation.instruction.sample_valid ||
            continuation.instruction.sampled_value != expected_value ||
            probe.reads != 1U ||
            deferred_result.instruction_pc != 0xAAAAAAAAU ||
            deferred_result.instruction_word != 0xBBBBBBBBU ||
            deferred_result.sampled_value != 0xDDDDDDDDU ||
            deferred_cpu.pc() != instruction_pc ||
            deferred_cpu.next_pc() != successor_pc)
            return false;

        // Exercise the remaining live architectural snapshot guards. Each
        // rejection must preserve the sampled transaction and caller output.
        const auto rejected_without_consuming = [&]() noexcept {
            return !commit_cpu_internal_memory_load_execution(
                    deferred_cpu, deferred_result, continuation) &&
                cpu_internal_memory_load_execution_is_coherent(continuation) &&
                continuation.instruction.phase ==
                    CpuInstructionContinuationPhase::ready_to_resume &&
                continuation.instruction.sample_valid &&
                continuation.instruction.sampled_value == expected_value &&
                probe.reads == 1U &&
                deferred_result.instruction_pc == 0xAAAAAAAAU &&
                deferred_result.instruction_word == 0xBBBBBBBBU &&
                deferred_result.sampled_value == 0xDDDDDDDDU;
        };

        deferred_cpu.set_pc(instruction_pc + 4U);
        if (!rejected_without_consuming()) return false;
        deferred_cpu.set_pc(instruction_pc);

        deferred_cpu.set_next_pc(successor_pc + 4U);
        if (!rejected_without_consuming()) return false;
        deferred_cpu.set_next_pc(successor_pc);

        deferred_cpu.set_in_delay_slot(true);
        if (!rejected_without_consuming()) return false;
        deferred_cpu.set_in_delay_slot(false);

        deferred_cpu.write_gpr(2U, 0x87654321U);
        if (!rejected_without_consuming()) return false;
        deferred_cpu.write_gpr(2U, 0x12345678U);

        deferred_cpu.write_gpr(1U, ram_address);
        if (!commit_cpu_internal_memory_load_execution(
                deferred_cpu, deferred_result, continuation) ||
            deferred_result.sampled_value != expected_value ||
            deferred_result.result_value != expected_value ||
            continuation.instruction.phase != CpuInstructionContinuationPhase::idle ||
            probe.reads != 1U)
            return false;
        if (execute_instruction(synchronous_cpu, instruction, synchronous_bus) !=
            StepResult::executed ||
            step_instruction(deferred_cpu, deferred_bus) != StepResult::exception_taken ||
            step_instruction(synchronous_cpu, synchronous_bus) != StepResult::exception_taken ||
            probe.reads != 1U || deferred_cpu.pc() != synchronous_cpu.pc() ||
            deferred_cpu.next_pc() != synchronous_cpu.next_pc() ||
            deferred_cpu.read_cop0(12U) != synchronous_cpu.read_cop0(12U) ||
            deferred_cpu.read_cop0(13U) != synchronous_cpu.read_cop0(13U) ||
            deferred_cpu.read_cop0(14U) != synchronous_cpu.read_cop0(14U))
            return false;
        for (std::uint32_t reg = 0U; reg < 32U; ++reg) {
            if (deferred_cpu.read_gpr(reg) != synchronous_cpu.read_gpr(reg))
                return false;
        }
    }

    // Misaligned LH/LW requests are synchronous address-error candidates:
    // they must be rejected before an internal transaction is issued, with
    // no sampled data, bus grant, or architectural state mutation.
    for (const auto operation : {Operation::lh, Operation::lw}) {
        CpuInternalMemoryLoadExecutionRequest invalid{};
        invalid.instruction.operation = operation;
        invalid.instruction.rs = 1U;
        invalid.instruction.rt = 2U;
        invalid.instruction.immediate = 1U;
        invalid.instruction.raw = operation == Operation::lh
            ? 0x84220001U : 0x8C220001U;
        invalid.instruction_pc = 0x80008000U;
        invalid.next_pc = 0x80008004U;
        invalid.rs_value = 0x80000100U;
        invalid.rt_value = 0xAABBCCDDU;
        const auto width = cpu_internal_memory_load_width(operation);
        invalid.architectural = {
            invalid.instruction_pc, invalid.instruction.raw,
            invalid.rs_value + 1U, invalid.rt_value, 2U, width, false,
            invalid.next_pc, 0U, 0U, false, false
        };
        invalid.internal = {
            invalid.rs_value + 1U, width, CpuInternalMemoryRegion::main_ram
        };
        CpuInternalMemoryLoadExecutionState rejected{};
        if (begin_cpu_internal_memory_load_execution(invalid, rejected) ||
            rejected.instruction.phase != CpuInstructionContinuationPhase::idle ||
            rejected.memory.phase != CpuInternalMemoryPhase::idle ||
            rejected.memory.sample_valid || rejected.result_consumed)
            return false;
    }

    // Differentially compare staged internal-memory retirement against
    // the production synchronous interpreter for every implemented load
    // opcode, including all byte offsets relevant to merge operations.
    if (!differential_load_case(Operation::lb, 0x20U, 1U, false) ||
        !differential_load_case(Operation::lbu, 0x24U, 2U, true) ||
        !differential_load_case(Operation::lh, 0x21U, 2U, false) ||
        !differential_load_case(Operation::lhu, 0x25U, 0U, true) ||
        !differential_load_case(Operation::lw, 0x23U, 0U, false) ||
        !differential_load_case(Operation::lwl, 0x22U, 1U, true) ||
        !differential_load_case(Operation::lwr, 0x26U, 2U, false) ||
        !differential_load_case(Operation::lwl, 0x22U, 1U, false, 2U) ||
        !differential_load_case(Operation::lwr, 0x26U, 2U, true, 2U))
        return false;

    return true;
}
