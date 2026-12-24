#include <nemesis/mips/cpu_state.hpp>
#include <nemesis/mips/exception.hpp>
#include <nemesis/mips/interpreter.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

auto test_cpu_state() -> bool {
    // Every occupied stage must move exactly one position, preserving the
    // complete instruction record; the outgoing WB record is retired.
    nemesis::mips::CpuPipelineState transition_pipeline{};
    for (std::size_t index = 0U;
         index < nemesis::mips::cpu_pipeline_stage_count; ++index) {
        auto& latch = transition_pipeline.stages()[index];
        latch.valid = true;
        latch.instruction_pc =
            0x80001000U + static_cast<std::uint32_t>(index * 4U);
        latch.instruction =
            0x24080001U + static_cast<std::uint32_t>(index);
        latch.source_value_1 = 0x11110000U +
            static_cast<std::uint32_t>(index);
        latch.writeback_value = 0xAAAA0000U +
            static_cast<std::uint32_t>(index);
        latch.gpr_read_mask = 1U << static_cast<unsigned>(index);
        latch.gpr_write_mask = 1U <<
            static_cast<unsigned>((index + 1U) % 32U);
    }
    const auto transition_before = transition_pipeline.stages();
    transition_pipeline.advance_one_cycle();
    if (transition_pipeline.stages()[0U] !=
            nemesis::mips::CpuPipelineLatch{})
        return false;
    for (std::size_t index = 1U;
         index < nemesis::mips::cpu_pipeline_stage_count; ++index) {
        if (transition_pipeline.stages()[index] !=
            transition_before[index - 1U])
            return false;
    }

    // IF->RD uses valid/ready transfer: backpressure preserves both
    // records, acceptance moves the exact payload, and an empty IF inserts
    // a bubble when RD is ready.
    nemesis::mips::CpuPipelineState handshake_pipeline{};
    auto& handshake_if = handshake_pipeline.stage(
        nemesis::mips::CpuPipelineStage::fetch);
    auto& handshake_rd = handshake_pipeline.stage(
        nemesis::mips::CpuPipelineStage::decode);
    handshake_if.valid = true;
    handshake_if.instruction_pc = 0x80003000U;
    handshake_if.instruction = 0x24020001U;
    handshake_if.gpr_read_mask = 1U << 1U;
    handshake_rd.valid = true;
    handshake_rd.instruction_pc = 0x80002FFCU;
    handshake_rd.writeback_value = 0xCAFEBABEU;
    const auto held_if = handshake_if;
    const auto held_rd = handshake_rd;
    if (handshake_pipeline.transfer_fetch_to_decode(false) ||
        handshake_if != held_if || handshake_rd != held_rd)
        return false;
    if (!handshake_pipeline.transfer_fetch_to_decode(true) ||
        handshake_if.valid || !handshake_rd.valid ||
        handshake_rd.instruction_pc != 0x80003000U ||
        handshake_rd.instruction != 0x24020001U ||
        handshake_rd.gpr_read_mask != (1U << 1U))
        return false;
    if (handshake_pipeline.transfer_fetch_to_decode(true) ||
        handshake_if.valid || handshake_rd.valid ||
        handshake_rd.instruction_pc != 0U ||
        handshake_rd.instruction != 0U)
        return false;

    // A taken-branch flush removes the younger IF entry but retains the
    // already-positioned architectural delay-slot instruction in RD.
    nemesis::mips::CpuPipelineState branch_flush_pipeline{};
    auto& branch_if = branch_flush_pipeline.stage(
        nemesis::mips::CpuPipelineStage::fetch);
    auto& branch_rd = branch_flush_pipeline.stage(
        nemesis::mips::CpuPipelineStage::decode);
    auto& branch_ex = branch_flush_pipeline.stage(
        nemesis::mips::CpuPipelineStage::execute);
    branch_if.valid = true;
    branch_if.instruction_pc = 0x80004008U;
    branch_if.instruction = 0x24030003U;
    branch_rd.valid = true;
    branch_rd.instruction_pc = 0x80004004U;
    branch_rd.instruction = 0x24020002U;
    branch_ex.valid = true;
    branch_ex.instruction_pc = 0x80004000U;
    branch_ex.branch_taken = true;
    branch_ex.branch_target = 0x80005000U;
    const auto delay_slot_before_flush = branch_rd;
    const auto branch_before_flush = branch_ex;
    branch_flush_pipeline.flush_fetch_preserving_delay_slot();
    if (branch_if.valid || branch_if.instruction_pc != 0U ||
        branch_rd != delay_slot_before_flush ||
        branch_ex != branch_before_flush)
        return false;

    // Flush arbitration is deterministic: exception/interrupt wins over
    // branch redirect, while a branch-only request preserves the delay slot.
    using nemesis::mips::CpuPipelineFlushAction;
    if (nemesis::mips::arbitrate_cpu_pipeline_flush(false, false) !=
            CpuPipelineFlushAction::none ||
        nemesis::mips::arbitrate_cpu_pipeline_flush(false, true) !=
            CpuPipelineFlushAction::branch_preserving_delay_slot ||
        nemesis::mips::arbitrate_cpu_pipeline_flush(true, false) !=
            CpuPipelineFlushAction::exception_or_interrupt ||
        nemesis::mips::arbitrate_cpu_pipeline_flush(true, true) !=
            CpuPipelineFlushAction::exception_or_interrupt)
        return false;

    // Applying a branch action preserves RD/older stages; applying an
    // exception action clears every stage, fetch snapshot, and RAW history.
    nemesis::mips::CpuPipelineState apply_branch_pipeline{};
    auto& apply_branch_if = apply_branch_pipeline.stage(
        nemesis::mips::CpuPipelineStage::fetch);
    auto& apply_branch_rd = apply_branch_pipeline.stage(
        nemesis::mips::CpuPipelineStage::decode);
    auto& apply_branch_ex = apply_branch_pipeline.stage(
        nemesis::mips::CpuPipelineStage::execute);
    apply_branch_if.valid = true;
    apply_branch_if.instruction_pc = 0x80006008U;
    apply_branch_rd.valid = true;
    apply_branch_rd.instruction_pc = 0x80006004U;
    apply_branch_ex.valid = true;
    apply_branch_ex.instruction_pc = 0x80006000U;
    const auto apply_branch_rd_before = apply_branch_rd;
    const auto apply_branch_ex_before = apply_branch_ex;
    apply_branch_pipeline.apply_flush_action(
        CpuPipelineFlushAction::branch_preserving_delay_slot);
    if (apply_branch_if.valid ||
        apply_branch_rd != apply_branch_rd_before ||
        apply_branch_ex != apply_branch_ex_before)
        return false;

    nemesis::mips::CpuPipelineState apply_exception_pipeline{};
    for (auto& latch : apply_exception_pipeline.stages()) {
        latch.valid = true;
        latch.instruction_pc = 0x80007000U;
        latch.instruction = 0x24020001U;
    }
    apply_exception_pipeline.fetch_result() = {
        true, 0x80007000U, 0x24020001U, 3U};
    apply_exception_pipeline.last_completed_instruction() = {
        true, 0x80007004U, 1U << 2U, 2U, true};
    apply_exception_pipeline.apply_flush_action(
        CpuPipelineFlushAction::exception_or_interrupt);
    if (apply_exception_pipeline.fetch_result().valid ||
        apply_exception_pipeline.last_completed_instruction().valid)
        return false;
    for (const auto& latch : apply_exception_pipeline.stages()) {
        if (latch != nemesis::mips::CpuPipelineLatch{}) return false;
    }

    // The combined operation must apply exception priority, not merely
    // report it: even with a simultaneous branch redirect, no delay-slot
    // latch or fetch snapshot may survive the exception flush.
    nemesis::mips::CpuPipelineState combined_flush_pipeline{};
    for (auto& latch : combined_flush_pipeline.stages()) {
        latch.valid = true;
        latch.instruction_pc = 0x80008000U;
    }
    combined_flush_pipeline.fetch_result() = {
        true, 0x80008000U, 0x24020001U, 1U};
    combined_flush_pipeline.last_completed_instruction().valid = true;
    if (combined_flush_pipeline.apply_arbitrated_flush(true, true) !=
            CpuPipelineFlushAction::exception_or_interrupt ||
        combined_flush_pipeline.fetch_result().valid ||
        combined_flush_pipeline.last_completed_instruction().valid)
        return false;
    for (const auto& latch : combined_flush_pipeline.stages()) {
        if (latch != nemesis::mips::CpuPipelineLatch{}) return false;
    }

    // The pure cycle planner gives cancellation and preservation events
    // deterministic precedence without mutating any pipeline state.
    using nemesis::mips::CpuPipelineCycleAction;
    using nemesis::mips::CpuPipelineCycleInputs;
    if (nemesis::mips::plan_cpu_pipeline_cycle({}) !=
            CpuPipelineCycleAction::advance ||
        nemesis::mips::plan_cpu_pipeline_cycle(
            {.decode_ready = false}) !=
            CpuPipelineCycleAction::hold_for_decode_backpressure ||
        nemesis::mips::plan_cpu_pipeline_cycle(
            {.branch_redirect_pending = true}) !=
            CpuPipelineCycleAction::hold_for_delay_slot_admission ||
        nemesis::mips::plan_cpu_pipeline_cycle(
            {.branch_redirect_pending = true,
             .delay_slot_admitted_to_decode = true}) !=
            CpuPipelineCycleAction::flush_younger_fetch_for_branch ||
        nemesis::mips::plan_cpu_pipeline_cycle(
            {.continuation_suspended = true,
             .branch_redirect_pending = true,
             .delay_slot_admitted_to_decode = true}) !=
            CpuPipelineCycleAction::hold_for_continuation ||
        nemesis::mips::plan_cpu_pipeline_cycle(
            {.debug_cancellation_pending = true,
             .continuation_suspended = true}) !=
            CpuPipelineCycleAction::hold_for_debug_boundary ||
        nemesis::mips::plan_cpu_pipeline_cycle(
            {.exception_or_interrupt_pending = true,
             .debug_cancellation_pending = true,
             .continuation_suspended = true,
             .branch_redirect_pending = true,
             .delay_slot_admitted_to_decode = true}) !=
            CpuPipelineCycleAction::cancel_for_exception_or_interrupt)
        return false;

    nemesis::mips::CpuPipelineState planner_immutability{};
    planner_immutability.stage(nemesis::mips::CpuPipelineStage::fetch) = {
        true, 0x80009000U, 0x24020001U};
    const auto planner_before = planner_immutability.stages();
    const auto planner_fetch_before = planner_immutability.fetch_result();
    const auto planner_history_before =
        planner_immutability.last_completed_instruction();
    const auto planner_action =
        nemesis::mips::plan_cpu_pipeline_cycle(CpuPipelineCycleInputs{
            .branch_redirect_pending = true,
            .delay_slot_admitted_to_decode = true});
    if (planner_action !=
            CpuPipelineCycleAction::flush_younger_fetch_for_branch ||
        planner_immutability.stages() != planner_before ||
        planner_immutability.fetch_result() != planner_fetch_before ||
        planner_immutability.last_completed_instruction().valid !=
            planner_history_before.valid)
        return false;

    // The full transition planner returns a complete immutable next-state
    // proposal. Ordinary advance shifts all stages; branch resolution moves
    // the admitted delay slot downstream and drops only younger IF; holds
    // preserve the exact snapshot; exceptions clear all observations.
    nemesis::mips::CpuPipelineState transition_source{};
    auto& source_if = transition_source.stage(
        nemesis::mips::CpuPipelineStage::fetch);
    auto& source_rd = transition_source.stage(
        nemesis::mips::CpuPipelineStage::decode);
    auto& source_ex = transition_source.stage(
        nemesis::mips::CpuPipelineStage::execute);
    auto& source_mem = transition_source.stage(
        nemesis::mips::CpuPipelineStage::memory);
    auto& source_wb = transition_source.stage(
        nemesis::mips::CpuPipelineStage::writeback);
    source_if = {true, 0x8000A008U, 0x24040004U};
    source_rd = {true, 0x8000A004U, 0x24030003U};
    source_ex = {true, 0x8000A000U, 0x24020002U};
    source_mem = {true, 0x80009FFCU, 0x24010001U};
    source_wb = {true, 0x80009FF8U, 0x24080008U};
    transition_source.fetch_result() = {
        true, 0x8000A008U, 0x24040004U, 2U};
    transition_source.last_completed_instruction() = {
        true, 0x8000A00CU, 1U << 8U, 8U, false};
    const auto source_snapshot = transition_source.stages();
    const auto source_fetch = transition_source.fetch_result();
    const auto source_history =
        transition_source.last_completed_instruction();

    const auto normal_plan = nemesis::mips::plan_cpu_pipeline_transition(
        transition_source, {});
    if (normal_plan.action != CpuPipelineCycleAction::advance ||
        normal_plan.stages[1U] != source_snapshot[0U] ||
        normal_plan.stages[2U] != source_snapshot[1U] ||
        normal_plan.stages[3U] != source_snapshot[2U] ||
        normal_plan.stages[4U] != source_snapshot[3U] ||
        normal_plan.stages[0U] != nemesis::mips::CpuPipelineLatch{} ||
        normal_plan.fetch_result != source_fetch ||
        normal_plan.last_completed_instruction != source_history)
        return false;

    const auto branch_plan = nemesis::mips::plan_cpu_pipeline_transition(
        transition_source, {.branch_redirect_pending = true,
                            .delay_slot_admitted_to_decode = true});
    if (branch_plan.action !=
            CpuPipelineCycleAction::flush_younger_fetch_for_branch ||
        branch_plan.stages[0U] != nemesis::mips::CpuPipelineLatch{} ||
        branch_plan.stages[1U] != nemesis::mips::CpuPipelineLatch{} ||
        branch_plan.stages[2U] != source_snapshot[1U] ||
        branch_plan.stages[3U] != source_snapshot[2U] ||
        branch_plan.stages[4U] != source_snapshot[3U] ||
        branch_plan.fetch_result != source_fetch ||
        branch_plan.last_completed_instruction != source_history)
        return false;

    const auto hold_plan = nemesis::mips::plan_cpu_pipeline_transition(
        transition_source, {.continuation_suspended = true});
    if (hold_plan.action != CpuPipelineCycleAction::hold_for_continuation ||
        hold_plan.stages != source_snapshot ||
        hold_plan.fetch_result != source_fetch ||
        hold_plan.last_completed_instruction != source_history)
        return false;

    const auto exception_plan = nemesis::mips::plan_cpu_pipeline_transition(
        transition_source, {.exception_or_interrupt_pending = true});
    if (exception_plan.action !=
            CpuPipelineCycleAction::cancel_for_exception_or_interrupt ||
        exception_plan.stages !=
            std::array<nemesis::mips::CpuPipelineLatch,
                nemesis::mips::cpu_pipeline_stage_count>{} ||
        exception_plan.fetch_result.valid ||
        exception_plan.last_completed_instruction.valid)
        return false;
    if (transition_source.stages() != source_snapshot ||
        transition_source.fetch_result() != source_fetch ||
        transition_source.last_completed_instruction() != source_history)
        return false;

    nemesis::mips::CpuState state{};

    // The staged pipeline starts as five explicit bubbles.
    const auto& initial_pipeline = state.cpu_pipeline_state();
    if (initial_pipeline.stages().size() !=
        nemesis::mips::cpu_pipeline_stage_count)
        return false;
    for (const auto& latch : initial_pipeline.stages()) {
        if (latch.valid || latch.instruction_pc != 0U ||
            latch.instruction != 0U || latch.memory_byte_enable != 0U)
            return false;
    }

    auto& fetch_latch = state.cpu_pipeline_state().stage(
        nemesis::mips::CpuPipelineStage::fetch);
    fetch_latch.valid = true;
    fetch_latch.instruction_pc = 0x80001000U;
    fetch_latch.instruction = 0x24080001U;
    fetch_latch.source_register_1 = 0U;
    fetch_latch.source_value_1 = 0x12345678U;
    auto& memory_latch = state.cpu_pipeline_state().stage(
        nemesis::mips::CpuPipelineStage::memory);
    memory_latch.valid = true;
    memory_latch.memory_address = 0x80002000U;
    memory_latch.memory_byte_enable = 0x0FU;
    if (!fetch_latch.valid || fetch_latch.instruction_pc != 0x80001000U ||
        !memory_latch.valid || memory_latch.memory_address != 0x80002000U ||
        state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode).valid)
        return false;
    // A held cycle must preserve all stage contents exactly.
    const auto held_pipeline = state.cpu_pipeline_state().stages();
    state.cpu_pipeline_state().hold_one_cycle();
    if (state.cpu_pipeline_state().stages() != held_pipeline)
        return false;

    // Advancing moves each valid latch exactly one stage downstream.
    state.cpu_pipeline_state().advance_one_cycle();
    if (state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::fetch).valid ||
        !state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode).valid ||
        state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode).instruction_pc !=
            0x80001000U ||
        !state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::writeback).valid ||
        state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::writeback).memory_address !=
            0x80002000U)
        return false;
    state.cpu_pipeline_state().clear_stage(
        nemesis::mips::CpuPipelineStage::decode);
    if (state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode).valid)
        return false;
    auto& pipeline_history =
        state.cpu_pipeline_state().last_completed_instruction();
    pipeline_history.valid = true;
    pipeline_history.successor_pc = 0x80001004U;
    pipeline_history.gpr_write_mask = 1U << 8U;
    pipeline_history.destination_register = 8U;
    pipeline_history.writeback_pending = false;
    state.cpu_pipeline_state().reset();
    if (state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::fetch).valid ||
        state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::memory).memory_byte_enable != 0U ||
        state.cpu_pipeline_state().last_completed_instruction().valid)
        return false;

    // Internal RAM/scratchpad execution has a distinct persistent owner.
    auto& internal_execution = state.cpu_internal_memory_load_execution();
    if (internal_execution.instruction.phase !=
            nemesis::mips::CpuInstructionContinuationPhase::idle ||
        static_cast<const void*>(&internal_execution) ==
            static_cast<const void*>(&state.cpu_load_execution()))
        return false;

    nemesis::mips::DecodedInstruction internal_load{};
    internal_load.raw = 0x8C220000U;
    internal_load.operation = nemesis::mips::Operation::lw;
    internal_load.rs = 1U;
    internal_load.rt = 2U;
    nemesis::mips::CpuInternalMemoryLoadExecutionRequest internal_request{};
    internal_request.instruction = internal_load;
    internal_request.instruction_pc = 0x80002000U;
    internal_request.next_pc = 0x80002004U;
    internal_request.rs_value = 0x80000100U;
    internal_request.rt_value = 0xAABBCCDDU;
    internal_request.architectural = {
        internal_request.instruction_pc, internal_load.raw,
        internal_request.rs_value, internal_request.rt_value, 2U, 4U, false,
        internal_request.next_pc, 0U, 0U, false, false
    };
    internal_request.internal = {
        internal_request.rs_value, 4U,
        nemesis::mips::CpuInternalMemoryRegion::main_ram
    };
    if (!nemesis::mips::begin_cpu_internal_memory_load_execution(
            internal_request, internal_execution) ||
        internal_execution.instruction.phase !=
            nemesis::mips::CpuInstructionContinuationPhase::suspended ||
        internal_execution.memory.phase !=
            nemesis::mips::CpuInternalMemoryPhase::issued)
        return false;


    // The compatibility accessors must alias the single composite owner,
    // rather than maintaining independent copies of deferred-load state.
    auto& load_execution = state.cpu_load_execution();
    if (&state.cpu_load_transaction() != &load_execution.dispatch.bus ||
        &state.cpu_memory_load() != &load_execution.dispatch.memory ||
        &state.instruction_continuation() != &load_execution.instruction ||
        state.cpu_load_execution().result_consumed)
        return false;

    const auto& const_state = state;
    if (&const_state.cpu_load_transaction() !=
            &const_state.cpu_load_execution().dispatch.bus ||
        &const_state.cpu_memory_load() !=
            &const_state.cpu_load_execution().dispatch.memory ||
        &const_state.instruction_continuation() !=
            &const_state.cpu_load_execution().instruction)
        return false;

    for (std::size_t i = 0; i < nemesis::mips::gpr_count; ++i) {
        if (state.read_gpr(i) != 0U) {
            return false;
        }
    }

    state.write_gpr(0U, 0xFFFFFFFFU);
    if (state.read_gpr(0U) != 0U) {
        return false;
    }

    state.write_gpr(1U, 0x12345678U);
    state.write_gpr(31U, 0x87654321U);
    if (state.read_gpr(1U) != 0x12345678U ||
        state.read_gpr(31U) != 0x87654321U) {
        return false;
    }

    state.write_gpr(nemesis::mips::gpr_count, 0xFFFFFFFFU);
    if (state.read_gpr(nemesis::mips::gpr_count) != 0U) {
        return false;
    }

    if (!state.write_queue().enqueue(0x00000100U, 0x11223344U) ||
        state.write_queue().size() != 1U) {
        return false;
    }

    // External load transactions are persistent CPU state, independent
    // from the architectural one-instruction pending-load register.
    const nemesis::mips::CpuLoadTransactionRequest transaction_request{
        0x80000100U, 0x00000100U, 0xCAFEBABEU, 5U,
        nemesis::mips::ExternalBusTransferWidth::bits32, false};
    if (!nemesis::mips::begin_cpu_load_transaction(
            transaction_request, state.cpu_load_transaction()) ||
        state.cpu_load_transaction().phase !=
            nemesis::mips::CpuLoadTransactionPhase::issued ||
        !nemesis::mips::grant_cpu_load_transaction(
            state.cpu_load_transaction()) ||
        state.cpu_load_transaction().phase !=
            nemesis::mips::CpuLoadTransactionPhase::granted ||
        state.has_pending_load())
        return false;
    const auto& persistent_transaction = state.cpu_load_transaction();
    if (persistent_transaction.request.destination_register != 5U ||
        persistent_transaction.request.destination_value_before != 0xCAFEBABEU)
        return false;

    const nemesis::mips::CpuMemoryLoadRequest suspended_request{
        0x80000104U, 0x8C280004U, 0x00000108U, 0xDEADBEEFU,
        8U, 4U, false};
    if (!nemesis::mips::begin_cpu_memory_load(
            suspended_request, state.cpu_memory_load()) ||
        !nemesis::mips::mark_cpu_memory_load_pending(state.cpu_memory_load()) ||
        state.cpu_memory_load().phase !=
            nemesis::mips::CpuMemoryOperationPhase::pending)
        return false;

    state.set_hi(0xAABBCCDDU);
    state.set_lo(0x11223344U);
    state.set_pc(0x80010000U);
    state.set_next_pc(0x80010004U);
    state.write_cop0(12U, 0x00000001U);

    const bool transaction_persisted =
        state.cpu_load_transaction().phase == nemesis::mips::CpuLoadTransactionPhase::granted &&
        !state.has_pending_load() &&
        state.cpu_memory_load().phase ==
            nemesis::mips::CpuMemoryOperationPhase::pending;
    const bool preserved_queue = state.write_queue().size() == 1U &&
        state.write_queue().front() != nullptr &&
        state.write_queue().front()->address == 0x00000100U;
    const bool registers_valid = state.hi() == 0xAABBCCDDU &&
        state.lo() == 0x11223344U &&
        state.pc() == 0x80010000U &&
        state.next_pc() == 0x80010004U &&
        state.read_cop0(12U) == 0x00000001U;
    // Production interpreter steps use the persistent CpuState scheduler.
    nemesis::mips::CpuState clock_cpu{};
    nemesis::mips::PsxBus clock_bus{};
    clock_cpu.set_pc(0x80000000U);
    clock_cpu.set_next_pc(0x80000004U);
    if (clock_bus.write32(0x80000000U, 0x24080001U) !=
            nemesis::mips::MemoryAccess::success ||
        clock_bus.write32(0x80000004U, 0x25090002U) !=
            nemesis::mips::MemoryAccess::success ||
        nemesis::mips::step_instruction(clock_cpu, clock_bus) !=
            nemesis::mips::StepResult::executed ||
        clock_cpu.read_gpr(8U) != 1U)
        return false;

    const auto first_step_cycles =
        clock_cpu.cpu_shared_clock_scheduler().ledger().total_cycles;
    if (first_step_cycles == 0U ||
        nemesis::mips::step_instruction(clock_cpu, clock_bus) !=
            nemesis::mips::StepResult::executed ||
        clock_cpu.read_gpr(9U) != 3U ||
        clock_cpu.cpu_shared_clock_scheduler().ledger().total_cycles <=
            first_step_cycles)
        return false;

    // Differential boundary fixture: the live interpreter observer is a
    // per-instruction RD snapshot, not a cycle-stepped five-stage trace.
    // The second ADDIU consumes the first instruction's result and publishes
    // its exact fetch/decode record plus the adjacent RAW edge.
    const auto& observed_pipeline = clock_cpu.cpu_pipeline_state();
    const auto& observed_decode = observed_pipeline.stage(
        nemesis::mips::CpuPipelineStage::decode);
    if (!observed_pipeline.fetch_result().valid ||
        observed_pipeline.fetch_result().instruction_pc != 0x80000004U ||
        observed_pipeline.fetch_result().instruction_word != 0x25090002U ||
        !observed_decode.valid ||
        observed_decode.instruction_pc != 0x80000004U ||
        observed_decode.instruction != 0x25090002U ||
        observed_decode.gpr_read_mask != (1U << 8U) ||
        observed_decode.gpr_write_mask != (1U << 9U) ||
        !observed_decode.raw_dependency ||
        observed_decode.raw_dependency_register_mask != (1U << 8U) ||
        observed_decode.raw_dependency_from_pending_load ||
        !observed_decode.execution_completed ||
        observed_decode.writeback_pending ||
        observed_decode.writeback_value != 3U ||
        !observed_pipeline.last_completed_instruction().valid ||
        observed_pipeline.last_completed_instruction().successor_pc !=
            0x80000008U ||
        observed_pipeline.last_completed_instruction().gpr_write_mask !=
            (1U << 9U))
        return false;
    for (const auto stage : {nemesis::mips::CpuPipelineStage::fetch,
             nemesis::mips::CpuPipelineStage::execute,
             nemesis::mips::CpuPipelineStage::memory,
             nemesis::mips::CpuPipelineStage::writeback}) {
        if (observed_pipeline.stage(stage).valid) return false;
    }

    // Architectural control-flow fixture: a taken BEQ must execute its
    // delay slot, skip the sequential instruction, and fetch the branch target.
    nemesis::mips::CpuState branch_cpu{};
    nemesis::mips::PsxBus branch_bus{};
    branch_cpu.set_pc(0x80010000U);
    branch_cpu.set_next_pc(0x80010004U);
    if (branch_bus.write32(0x80010000U, 0x10000002U) !=
            nemesis::mips::MemoryAccess::success ||
        branch_bus.write32(0x80010004U, 0x24080001U) !=
            nemesis::mips::MemoryAccess::success ||
        branch_bus.write32(0x80010008U, 0x24090002U) !=
            nemesis::mips::MemoryAccess::success ||
        branch_bus.write32(0x8001000CU, 0x240A0003U) !=
            nemesis::mips::MemoryAccess::success)
        return false;
    if (nemesis::mips::step_instruction(branch_cpu, branch_bus) !=
            nemesis::mips::StepResult::executed ||
        branch_cpu.pc() != 0x80010004U ||
        branch_cpu.next_pc() != 0x8001000CU ||
        !branch_cpu.in_delay_slot() ||
        branch_cpu.cpu_pipeline_state().fetch_result().instruction_pc !=
            0x80010000U ||
        branch_cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode).instruction !=
            0x10000002U)
        return false;
    if (nemesis::mips::step_instruction(branch_cpu, branch_bus) !=
            nemesis::mips::StepResult::executed ||
        branch_cpu.read_gpr(8U) != 1U ||
        branch_cpu.read_gpr(9U) != 0U ||
        branch_cpu.pc() != 0x8001000CU ||
        branch_cpu.next_pc() != 0x80010010U ||
        branch_cpu.in_delay_slot() ||
        branch_cpu.cpu_pipeline_state().fetch_result().instruction_pc !=
            0x80010004U ||
        branch_cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode).instruction !=
            0x24080001U)
        return false;
    if (nemesis::mips::step_instruction(branch_cpu, branch_bus) !=
            nemesis::mips::StepResult::executed ||
        branch_cpu.read_gpr(10U) != 3U ||
        branch_cpu.read_gpr(9U) != 0U ||
        branch_cpu.cpu_pipeline_state().fetch_result().instruction_pc !=
            0x8001000CU ||
        branch_cpu.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::decode).instruction !=
            0x240A0003U)
        return false;

    // A synchronous exception in an architectural delay slot must flush
    // every shadow stage and diagnostic record while preserving the
    // interpreter's EPC/BD exception semantics.
    nemesis::mips::CpuState exception_cpu{};
    nemesis::mips::PsxBus exception_bus{};
    constexpr std::uint32_t exception_branch_pc = 0x80011000U;
    if (exception_bus.write32(exception_branch_pc, 0x10000002U) !=
            nemesis::mips::MemoryAccess::success ||
        exception_bus.write32(exception_branch_pc + 4U, 0x0000000CU) !=
            nemesis::mips::MemoryAccess::success)
        return false;
    exception_cpu.set_pc(exception_branch_pc);
    exception_cpu.set_next_pc(exception_branch_pc + 4U);
    if (nemesis::mips::step_instruction(exception_cpu, exception_bus) !=
            nemesis::mips::StepResult::executed ||
        !exception_cpu.in_delay_slot() ||
        !exception_cpu.cpu_pipeline_state().fetch_result().valid)
        return false;
    if (nemesis::mips::step_instruction(exception_cpu, exception_bus) !=
            nemesis::mips::StepResult::exception_taken ||
        exception_cpu.read_cop0(nemesis::mips::cop0_epc) != exception_branch_pc ||
        (exception_cpu.read_cop0(nemesis::mips::cop0_cause) &
            nemesis::mips::cop0_cause_branch_delay) == 0U ||
        exception_cpu.pc() != 0x80000080U ||
        exception_cpu.next_pc() != 0x80000084U ||
        exception_cpu.in_delay_slot() ||
        exception_cpu.cpu_pipeline_state().fetch_result().valid ||
        exception_cpu.cpu_pipeline_state().last_completed_instruction().valid)
        return false;
    for (const auto& latch : exception_cpu.cpu_pipeline_state().stages()) {
        if (latch != nemesis::mips::CpuPipelineLatch{}) return false;
    }

    // A reserved instruction in a taken branch delay slot must report RI
    // while retaining the branch EPC/BD metadata and flushing shadow state.
    nemesis::mips::CpuState reserved_cpu{};
    nemesis::mips::PsxBus reserved_bus{};
    constexpr std::uint32_t reserved_branch_pc = 0x80012000U;
    if (reserved_bus.write32(reserved_branch_pc, 0x10000002U) !=
            nemesis::mips::MemoryAccess::success ||
        reserved_bus.write32(reserved_branch_pc + 4U, 0xFFFFFFFFU) !=
            nemesis::mips::MemoryAccess::success)
        return false;
    reserved_cpu.set_pc(reserved_branch_pc);
    reserved_cpu.set_next_pc(reserved_branch_pc + 4U);
    if (nemesis::mips::step_instruction(reserved_cpu, reserved_bus) !=
            nemesis::mips::StepResult::executed ||
        !reserved_cpu.in_delay_slot())
        return false;
    if (nemesis::mips::step_instruction(reserved_cpu, reserved_bus) !=
            nemesis::mips::StepResult::exception_taken ||
        reserved_cpu.read_cop0(nemesis::mips::cop0_epc) !=
            reserved_branch_pc ||
        (reserved_cpu.read_cop0(nemesis::mips::cop0_cause) & 0x7CU) !=
            (static_cast<std::uint32_t>(
                nemesis::mips::ExceptionCode::reserved_instruction) << 2U) ||
        (reserved_cpu.read_cop0(nemesis::mips::cop0_cause) &
            nemesis::mips::cop0_cause_branch_delay) == 0U ||
        (reserved_cpu.read_cop0(nemesis::mips::cop0_cause) &
            nemesis::mips::cop0_cause_branch_taken) == 0U ||
        reserved_cpu.read_cop0(nemesis::mips::cop0_tar) !=
            reserved_branch_pc + 12U ||
        reserved_cpu.pc() != 0x80000080U ||
        reserved_cpu.next_pc() != 0x80000084U ||
        reserved_cpu.in_delay_slot() ||
        reserved_cpu.cpu_pipeline_state().fetch_result().valid ||
        reserved_cpu.cpu_pipeline_state().last_completed_instruction().valid)
        return false;
    for (const auto& latch : reserved_cpu.cpu_pipeline_state().stages()) {
        if (latch != nemesis::mips::CpuPipelineLatch{}) return false;
    }

    // An enabled interrupt recognized at the delay-slot fetch boundary
    // must cancel the slot before its opcode executes, while retaining the
    // branch-delay exception context.
    nemesis::mips::CpuState interrupt_cpu{};
    nemesis::mips::PsxBus interrupt_bus{};
    constexpr std::uint32_t interrupt_branch_pc = 0x80013000U;
    constexpr std::uint32_t interrupt_line = 1U << 10U;
    if (interrupt_bus.write32(interrupt_branch_pc, 0x10000002U) !=
            nemesis::mips::MemoryAccess::success ||
        interrupt_bus.write32(interrupt_branch_pc + 4U, 0x24080007U) !=
            nemesis::mips::MemoryAccess::success)
        return false;
    interrupt_cpu.set_pc(interrupt_branch_pc);
    interrupt_cpu.set_next_pc(interrupt_branch_pc + 4U);
    if (nemesis::mips::step_instruction(interrupt_cpu, interrupt_bus) !=
            nemesis::mips::StepResult::executed ||
        !interrupt_cpu.in_delay_slot())
        return false;
    interrupt_cpu.write_cop0(nemesis::mips::cop0_status,
        1U | interrupt_line);
    // The PsxBus step adapter refreshes Cause.IP2 from the interrupt
    // controller, so drive the real controller source and mask as well as
    // the COP0 status enable instead of synthesizing Cause alone.
    interrupt_bus.interrupts().request(interrupt_line);
    interrupt_bus.interrupts().write_mask(interrupt_line);
    interrupt_cpu.write_cop0(nemesis::mips::cop0_cause, interrupt_line);
    if (!nemesis::mips::interrupt_pending(interrupt_cpu) ||
        nemesis::mips::step_instruction(interrupt_cpu, interrupt_bus) !=
            nemesis::mips::StepResult::exception_taken ||
        interrupt_cpu.read_gpr(8U) != 0U ||
        interrupt_cpu.read_cop0(nemesis::mips::cop0_epc) !=
            interrupt_branch_pc ||
        (interrupt_cpu.read_cop0(nemesis::mips::cop0_cause) & 0x7CU) != 0U ||
        (interrupt_cpu.read_cop0(nemesis::mips::cop0_cause) &
            nemesis::mips::cop0_cause_branch_delay) == 0U ||
        (interrupt_cpu.read_cop0(nemesis::mips::cop0_cause) &
            nemesis::mips::cop0_cause_branch_taken) == 0U ||
        interrupt_cpu.read_cop0(nemesis::mips::cop0_tar) !=
            interrupt_branch_pc + 12U ||
        interrupt_cpu.pc() != 0x80000080U ||
        interrupt_cpu.next_pc() != 0x80000084U ||
        interrupt_cpu.in_delay_slot() ||
        interrupt_cpu.cpu_pipeline_state().fetch_result().valid ||
        interrupt_cpu.cpu_pipeline_state().last_completed_instruction().valid)
        return false;
    for (const auto& latch : interrupt_cpu.cpu_pipeline_state().stages()) {
        if (latch != nemesis::mips::CpuPipelineLatch{}) return false;
    }

    // An interrupt at an untaken branch's delay-slot boundary still reports
    // BD, but must not synthesize BT or overwrite TAR with a branch target.
    nemesis::mips::CpuState untaken_interrupt_cpu{};
    nemesis::mips::PsxBus untaken_interrupt_bus{};
    constexpr std::uint32_t untaken_branch_pc = 0x80014000U;
    constexpr std::uint32_t untaken_interrupt_line = 1U << 10U;
    constexpr std::uint32_t untaken_tar_sentinel = 0xCAFEBABEU;
    if (untaken_interrupt_bus.write32(untaken_branch_pc, 0x14000002U) !=
            nemesis::mips::MemoryAccess::success ||
        untaken_interrupt_bus.write32(untaken_branch_pc + 4U, 0x24080009U) !=
            nemesis::mips::MemoryAccess::success)
        return false;
    untaken_interrupt_cpu.set_pc(untaken_branch_pc);
    untaken_interrupt_cpu.set_next_pc(untaken_branch_pc + 4U);
    untaken_interrupt_cpu.write_cop0(
        nemesis::mips::cop0_tar, untaken_tar_sentinel);
    if (nemesis::mips::step_instruction(
            untaken_interrupt_cpu, untaken_interrupt_bus) !=
            nemesis::mips::StepResult::executed ||
        !untaken_interrupt_cpu.in_delay_slot() ||
        untaken_interrupt_cpu.delay_slot_branch_taken() ||
        untaken_interrupt_cpu.next_pc() != untaken_branch_pc + 8U)
        return false;
    untaken_interrupt_cpu.write_cop0(nemesis::mips::cop0_status,
        1U | untaken_interrupt_line);
    untaken_interrupt_bus.interrupts().request(untaken_interrupt_line);
    untaken_interrupt_bus.interrupts().write_mask(untaken_interrupt_line);
    // Keep the CPU's sampled Cause.IP state explicit, matching the established
    // interrupt-boundary fixture; the controller owns the hardware request.
    untaken_interrupt_cpu.write_cop0(
        nemesis::mips::cop0_cause, untaken_interrupt_line);
    if (!nemesis::mips::interrupt_pending(untaken_interrupt_cpu) ||
        nemesis::mips::step_instruction(
            untaken_interrupt_cpu, untaken_interrupt_bus) !=
            nemesis::mips::StepResult::exception_taken ||
        untaken_interrupt_cpu.read_gpr(8U) != 0U ||
        untaken_interrupt_cpu.read_cop0(nemesis::mips::cop0_epc) !=
            untaken_branch_pc ||
        (untaken_interrupt_cpu.read_cop0(nemesis::mips::cop0_cause) & 0x7CU) != 0U ||
        (untaken_interrupt_cpu.read_cop0(nemesis::mips::cop0_cause) &
            nemesis::mips::cop0_cause_branch_delay) == 0U ||
        (untaken_interrupt_cpu.read_cop0(nemesis::mips::cop0_cause) &
            nemesis::mips::cop0_cause_branch_taken) != 0U ||
        untaken_interrupt_cpu.read_cop0(nemesis::mips::cop0_tar) !=
            untaken_tar_sentinel ||
        untaken_interrupt_cpu.pc() != 0x80000080U ||
        untaken_interrupt_cpu.next_pc() != 0x80000084U ||
        untaken_interrupt_cpu.in_delay_slot() ||
        untaken_interrupt_cpu.cpu_pipeline_state().fetch_result().valid ||
        untaken_interrupt_cpu.cpu_pipeline_state().last_completed_instruction().valid)
        return false;
    for (const auto& latch : untaken_interrupt_cpu.cpu_pipeline_state().stages()) {
        if (latch != nemesis::mips::CpuPipelineLatch{}) return false;
    }

    // Reset must discard an in-flight, not-yet-sampled internal RAM load
    // together with the scheduler and the rest of the CPU execution state.
    using namespace nemesis::mips;
    DecodedInstruction reset_load_instruction{};
    reset_load_instruction.raw = 0x80220000U;
    reset_load_instruction.operation = Operation::lb;
    reset_load_instruction.rs = 1U;
    reset_load_instruction.rt = 2U;
    reset_load_instruction.immediate = 0;
    clock_cpu.write_gpr(1U, 0x00001000U);
    CpuInternalMemoryLoadExecutionRequest reset_load_request{
        reset_load_instruction,
        0x80001000U,
        0x80001004U,
        false,
        0x00001000U,
        0U,
        CpuMemoryLoadRequest{
            0x80001000U, reset_load_instruction.raw, 0x00001000U,
            0U, 2U, 1U, false, 0x80001004U,
            0U, 0U, false, false},
        CpuInternalMemoryRequest{
            0x00001000U, 1U, CpuInternalMemoryRegion::main_ram}
    };
    if (!begin_cpu_internal_memory_load_execution(
            reset_load_request,
            clock_cpu.cpu_internal_memory_load_execution()) ||
        clock_cpu.cpu_internal_memory_load_execution().instruction.phase !=
            CpuInstructionContinuationPhase::suspended ||
        clock_cpu.cpu_internal_memory_load_execution().memory.phase !=
            CpuInternalMemoryPhase::issued)
        return false;
    clock_cpu.reset();
    if (clock_cpu.cpu_shared_clock_scheduler().ledger().total_cycles != 0U ||
        clock_cpu.pc() != 0U ||
        clock_cpu.cpu_internal_memory_load_execution().instruction.phase !=
            CpuInstructionContinuationPhase::idle ||
        clock_cpu.cpu_internal_memory_load_execution().memory.phase !=
            CpuInternalMemoryPhase::idle ||
        clock_cpu.cpu_internal_memory_load_execution().instruction.sample_valid ||
        clock_cpu.cpu_internal_memory_load_execution().result_consumed)
        return false;

    // Store continuation payload staging is tested independently from the
    // live interpreter driver. Capture the effective address and source value
    // once, then verify every lane transformation survives staged retirement.
    struct StoreCase final {
        Operation operation;
        std::uint32_t address;
        std::uint32_t bus_value;
        std::uint8_t byte_enable;
    };
    constexpr std::array<StoreCase, 13U> store_cases{{
        {Operation::sb,   0x1001U, 0x000000D4U, 0x02U},
        {Operation::sh,   0x1002U, 0xC3D40000U, 0x0CU},
        {Operation::sw,   0x1000U, 0xA1B2C3D4U, 0x0FU},
        {Operation::swl,  0x1000U, 0x000000A1U, 0x01U},
        {Operation::swl,  0x1001U, 0x0000A1B2U, 0x03U},
        {Operation::swl,  0x1002U, 0x00A1B2C3U, 0x07U},
        {Operation::swl,  0x1003U, 0xA1B2C3D4U, 0x0FU},
        {Operation::swr,  0x1000U, 0xA1B2C3D4U, 0x0FU},
        {Operation::swr,  0x1001U, 0xB2C3D400U, 0x0EU},
        {Operation::swr,  0x1002U, 0xC3D40000U, 0x0CU},
        {Operation::swr,  0x1003U, 0xD4000000U, 0x08U},
        {Operation::sb,   0x1003U, 0x000000D4U, 0x08U},
        {Operation::sh,   0x1000U, 0x0000C3D4U, 0x03U}
    }};
    // Exercise the newer store-continuation lifecycle against the same
    // complete lane matrix. This verifies that its payload staging agrees
    // with the established instruction-continuation path for every offset.
    for (const auto& test_case : store_cases) {
        DecodedInstruction store_instruction{};
        store_instruction.raw = 0xA0000000U;
        store_instruction.operation = test_case.operation;
        store_instruction.rs = 1U;
        store_instruction.rt = 2U;
        CpuStoreContinuationState staged_store{};
        if (!begin_cpu_store_continuation(
                store_instruction, 0x80017000U, 0x80017004U, false,
                test_case.address, 0x12340000U, 0xA1B2C3D4U, staged_store) ||
            !validate_cpu_store_continuation(staged_store) ||
            !stage_cpu_store_continuation_payload(staged_store))
            return false;
        const auto expected_address =
            (test_case.operation == Operation::swl ||
             test_case.operation == Operation::swr)
                ? (test_case.address & ~3U) : test_case.address;
        if (staged_store.bus_address != expected_address ||
            staged_store.bus_value != test_case.bus_value ||
            staged_store.byte_enable != test_case.byte_enable ||
            staged_store.phase != CpuStoreContinuationPhase::payload_staged ||
            !cancel_unpublished_cpu_store_continuation(staged_store) ||
            staged_store.phase != CpuStoreContinuationPhase::idle)
            return false;
    }

    for (const auto& test_case : store_cases) {
        DecodedInstruction store_instruction{};
        store_instruction.raw = 0xA0000000U;
        store_instruction.operation = test_case.operation;
        store_instruction.rs = 1U;
        store_instruction.rt = 2U;
        CpuInstructionContinuation continuation{};
        if (!capture_cpu_instruction_continuation(
                store_instruction, 0x80010000U, 0x80010004U, false,
                0x00001000U, 0xA1B2C3D4U, continuation) ||
            !suspend_cpu_instruction_continuation(
                continuation, test_case.address) ||
            !prepare_cpu_instruction_resume(0U, continuation) ||
            !stage_cpu_instruction_store_from_snapshot(continuation) ||
            stage_cpu_instruction_store_from_snapshot(continuation) ||
            !stage_cpu_instruction_pc_update(
                0x80010004U, 0x80010008U, false, continuation))
            return false;
        CpuInstructionContinuationEffects effects{};
        if (!take_cpu_instruction_continuation_effects(effects, continuation) ||
            effects.memory_write_address != test_case.address -
                ((test_case.operation == Operation::swl ||
                  test_case.operation == Operation::swr)
                    ? (test_case.address & 3U) : 0U) ||
            effects.memory_write_value != test_case.bus_value ||
            effects.memory_write_byte_enable != test_case.byte_enable ||
            effects.memory_write_operation != test_case.operation ||
            continuation.phase != CpuInstructionContinuationPhase::idle ||
            take_cpu_instruction_continuation_effects(effects, continuation))
            return false;
    }

    // Store publication has an explicit, monotonic lifecycle. Before
    // enqueue the continuation may be cancelled; after enqueue only the
    // matching queue entry may retire it, and duplicate publication is denied.
    const DecodedInstruction captured_swr{
        0U, Operation::swr, 1U, 2U, 0U, 0U, 3, 0U, 0U};
    CpuStoreContinuationState store_lifecycle{};
    if (!begin_cpu_store_continuation(
            captured_swr, 0x80018000U, 0x80018004U, true, 0x00002003U,
            0x00002000U, 0xA1B2C3D4U, store_lifecycle) ||
        begin_cpu_store_continuation(
            captured_swr, 0x80018000U, 0x80018004U, true, 0x00002003U,
            0x00002000U, 0xA1B2C3D4U, store_lifecycle) ||
        store_lifecycle.phase != CpuStoreContinuationPhase::captured ||
        !validate_cpu_store_continuation(store_lifecycle) ||
        !stage_cpu_store_continuation_payload(store_lifecycle) ||
        stage_cpu_store_continuation_payload(store_lifecycle) ||
        store_lifecycle.bus_address != 0x00002000U ||
        store_lifecycle.bus_value != 0xD4000000U ||
        store_lifecycle.byte_enable != 0x08U ||
        !mark_cpu_store_continuation_enqueued(7U, store_lifecycle) ||
        mark_cpu_store_continuation_enqueued(8U, store_lifecycle) ||
        cancel_unpublished_cpu_store_continuation(store_lifecycle) ||
        mark_cpu_store_continuation_retired(8U, store_lifecycle) ||
        store_lifecycle.phase != CpuStoreContinuationPhase::enqueued ||
        !mark_cpu_store_continuation_retired(7U, store_lifecycle) ||
        mark_cpu_store_continuation_retired(7U, store_lifecycle) ||
        store_lifecycle.phase != CpuStoreContinuationPhase::retired ||
        store_lifecycle.instruction_pc != 0x80018000U ||
        store_lifecycle.next_pc != 0x80018004U ||
        !store_lifecycle.in_delay_slot ||
        store_lifecycle.instruction.operation != Operation::swr ||
        store_lifecycle.rs_value != 0x00002000U ||
        store_lifecycle.rt_value != 0xA1B2C3D4U ||
        store_lifecycle.queue_entry_id != 7U)
        return false;

    CpuStoreContinuationState invalid_alignment_store{};
    const DecodedInstruction captured_sh{
        0U, Operation::sh, 1U, 2U, 0U, 0U, 1, 0U, 0U};
    if (!begin_cpu_store_continuation(
            captured_sh, 0x80018800U, 0x80018804U, false, 0x00003001U,
            0x00003000U, 0x12345678U, invalid_alignment_store) ||
        validate_cpu_store_continuation(invalid_alignment_store) ||
        invalid_alignment_store.phase != CpuStoreContinuationPhase::captured ||
        !cancel_unpublished_cpu_store_continuation(invalid_alignment_store))
        return false;

    CpuStoreContinuationState cancellable_store{};
    const DecodedInstruction captured_sb{
        0U, Operation::sb, 1U, 2U, 0U, 0U, 0, 0U, 0U};
    if (!begin_cpu_store_continuation(
            captured_sb, 0x80019000U, 0x80019004U, false, 0x00003000U,
            0x00003000U, 0x12345678U, cancellable_store) ||
        !validate_cpu_store_continuation(cancellable_store) ||
        !cancel_unpublished_cpu_store_continuation(cancellable_store) ||
        cancellable_store.phase != CpuStoreContinuationPhase::idle)
        return false;

    CpuState store_reset_cpu{};
    const DecodedInstruction captured_sw{
        0U, Operation::sw, 1U, 2U, 0U, 0U, 0, 0U, 0U};
    if (!begin_cpu_store_continuation(
            captured_sw, 0x8001A000U, 0x8001A004U, false, 0x00004000U,
            0x00004000U, 0xCAFEBABEU,
            store_reset_cpu.cpu_store_continuation()))
        return false;
    store_reset_cpu.reset();
    if (store_reset_cpu.cpu_store_continuation().phase !=
            CpuStoreContinuationPhase::idle)
        return false;

    // BIOS-entry reset establishes the documented reset vector and BEV
    // bit, while clearing previously pending CPU execution state.
    nemesis::mips::CpuState bios_entry_cpu{};
    bios_entry_cpu.write_gpr(8U, 0xDEADBEEFU);
    bios_entry_cpu.set_hi(0x12345678U);
    bios_entry_cpu.set_lo(0x87654321U);
    bios_entry_cpu.set_pc(0x80000000U);
    bios_entry_cpu.set_next_pc(0x80000004U);
    bios_entry_cpu.write_cop0(12U, 0xFFFFFFFFU);
    bios_entry_cpu.write_cop0(15U, 0xFFFFFFFFU);
    bios_entry_cpu.reset_to_bios_entry();
    if (bios_entry_cpu.pc() != CpuState::psx_bios_entry_address ||
        bios_entry_cpu.next_pc() != CpuState::psx_bios_entry_address + 4U ||
        bios_entry_cpu.read_cop0(12U) != CpuState::psx_reset_status_bev ||
        bios_entry_cpu.read_cop0(15U) != CpuState::psx_r3000a_prid ||
        bios_entry_cpu.read_gpr(8U) != 0U ||
        bios_entry_cpu.hi() != 0U || bios_entry_cpu.lo() != 0U ||
        bios_entry_cpu.in_delay_slot() ||
        bios_entry_cpu.has_pending_load() ||
        !bios_entry_cpu.write_queue().empty() ||
        bios_entry_cpu.cpu_internal_memory_load_execution().instruction.phase !=
            CpuInstructionContinuationPhase::idle ||
        bios_entry_cpu.cpu_shared_clock_scheduler().ledger().total_cycles != 0U)
        return false;

    auto& reset_history =
        state.cpu_pipeline_state().last_completed_instruction();
    reset_history.valid = true;
    reset_history.successor_pc = 0x80002004U;
    reset_history.gpr_write_mask = 1U << 9U;
    reset_history.destination_register = 9U;
    reset_history.writeback_pending = true;
    state.reset();
    return !state.cpu_pipeline_state().last_completed_instruction().valid &&
        preserved_queue && registers_valid && transaction_persisted &&
        state.write_queue().empty() && state.pc() == 0U &&
        state.read_gpr(1U) == 0U &&
        state.cpu_load_transaction().phase == nemesis::mips::CpuLoadTransactionPhase::idle &&
        !state.cpu_load_transaction().sample_valid &&
        state.cpu_memory_load().phase ==
            nemesis::mips::CpuMemoryOperationPhase::idle &&
        state.cpu_load_execution().instruction.phase ==
            nemesis::mips::CpuInstructionContinuationPhase::idle &&
        state.cpu_load_execution().dispatch.bus.phase ==
            nemesis::mips::CpuLoadTransactionPhase::idle &&
        state.cpu_load_execution().dispatch.memory.phase ==
            nemesis::mips::CpuMemoryOperationPhase::idle &&
        !state.cpu_load_execution().result_consumed &&
        state.cpu_internal_memory_load_execution().instruction.phase ==
            nemesis::mips::CpuInstructionContinuationPhase::idle &&
        state.cpu_internal_memory_load_execution().memory.phase ==
            nemesis::mips::CpuInternalMemoryPhase::idle &&
        state.cpu_shared_clock_scheduler().ledger().total_cycles == 0U &&
        !state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::fetch).valid &&
        !state.cpu_pipeline_state().stage(
            nemesis::mips::CpuPipelineStage::writeback).valid;

}
