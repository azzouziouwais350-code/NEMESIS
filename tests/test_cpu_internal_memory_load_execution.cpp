#include <nemesis/mips/cpu_internal_memory_load_execution.hpp>
#include <nemesis/mips/cpu_shared_clock_scheduler.hpp>

#include <cstdint>

namespace {

struct LoadProbe final {
    bool grant{};
    std::uint32_t prepares{};
    std::uint32_t grants{};
    std::uint32_t reads{};
    std::uint32_t value{};
};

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
    ++static_cast<LoadProbe*>(context)->prepares;
    return true;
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
    value = probe.value;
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

    // Resume after the caller has yielded control. The original decoded
    // instruction, branch-delay metadata and destination snapshot survive.
    probe.grant = true;
    if (step_cpu_internal_memory_load_execution(
            &probe, grant_load, prepare_load, read_load, state,
            bus, cpu, scheduler, synchronize) !=
            CpuInternalMemoryStepResult::completed ||
        state.instruction.phase != CpuInstructionContinuationPhase::suspended ||
        !state.instruction.sample_valid ||
        state.instruction.sampled_value != 0x80U ||
        probe.prepares != 1U || probe.grants != 2U || probe.reads != 1U ||
        scheduler.ledger().total_cycles != 1U ||
        !cpu_internal_memory_load_execution_is_coherent(state))
        return false;

    // Signed-byte extension is the same pure transform used by the
    // synchronous interpreter. Completion does not re-read memory.
    if (!complete_cpu_internal_memory_load_execution(state) ||
        state.instruction.phase !=
            CpuInstructionContinuationPhase::ready_to_resume ||
        state.instruction.result_value != 0xFFFFFF80U ||
        probe.reads != 1U ||
        !cpu_internal_memory_load_execution_is_coherent(state))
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
        probe.reads != 1U ||
        !cpu_internal_memory_load_execution_is_coherent(state))
        return false;

    // A consumed result cannot be delivered twice; retirement is an explicit
    // acknowledgement after the caller commits its architectural effects.
    if (consume_cpu_internal_memory_load_execution(result, state) ||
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

    return true;
}
