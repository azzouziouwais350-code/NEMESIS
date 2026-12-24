#pragma once

#include <nemesis/mips/instruction.hpp>

#include <cstdint>

namespace nemesis::mips {

// Captured instruction context for a future resumable execution path.
// This is data-only: it does not fetch, execute, access memory, or advance time.
enum class CpuInstructionExceptionClass : std::uint8_t {
    general,
    debug
};

enum class CpuInstructionContinuationPhase : std::uint8_t {
    idle,
    captured,
    suspended,
    ready_to_resume,
    exception_pending
};

struct CpuInstructionException final {
    bool valid{};
    CpuInstructionExceptionClass exception_class{CpuInstructionExceptionClass::general};
    bool interrupt{};
    std::uint8_t code{};
    std::uint32_t epc{};
    bool branch_delay{};
    bool bad_vaddr_valid{};
    std::uint32_t bad_vaddr{};
    std::uint32_t cause{};
    std::uint32_t status{};
    std::uint32_t vector_pc{};
    std::uint32_t vector_next_pc{};
    bool cancel_pending_load{true};
    std::uint32_t debug_status_set_bits{};
    bool branch_taken{};
    bool target_address_valid{};
    std::uint32_t target_address{};
};

struct CpuInstructionContinuationEffects final {
    bool gpr_write_valid{};
    std::uint8_t gpr_destination{};
    std::uint32_t gpr_value{};
    bool pc_update_valid{};
    std::uint32_t pc_value{};
    std::uint32_t next_pc_value{};
    bool delay_slot_after{};
    bool hi_write_valid{};
    std::uint32_t hi_value{};
    bool lo_write_valid{};
    std::uint32_t lo_value{};
    bool cop0_write_valid{};
    std::uint8_t cop0_destination{};
    std::uint32_t cop0_value{};
    bool memory_write_valid{};
    std::uint32_t memory_write_address{};
    std::uint32_t memory_write_value{};
    std::uint8_t memory_write_byte_enable{};
    Operation memory_write_operation{Operation::unknown};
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
    CpuInstructionException exception{};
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

// Non-memory instructions can use the same staged-retirement boundary
// without fabricating a memory address or a bus sample.
[[nodiscard]] constexpr auto prepare_cpu_non_memory_instruction_resume(
    std::uint32_t result_value,
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::captured ||
        is_memory_access_operation(state.instruction.operation))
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
            destination != state.destination_register))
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

// Stage a store bus transaction without performing the write. The
// caller supplies the already lane-positioned bus value and byte-enable mask.
[[nodiscard]] constexpr auto stage_cpu_instruction_memory_write(
    std::uint32_t address,
    std::uint32_t bus_value,
    std::uint8_t byte_enable,
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::ready_to_resume ||
        !state.result_valid || !is_store_operation(state.instruction.operation) ||
        !state.effective_address_valid || state.effects.memory_write_valid)
        return false;

    const auto offset = state.effective_address & 3U;
    std::uint8_t expected_mask = 0U;
    std::uint32_t expected_address = state.effective_address;
    std::uint32_t expected_bus_value = state.rt_value;
    switch (state.instruction.operation) {
    case Operation::sb:
        expected_mask = static_cast<std::uint8_t>(1U << offset);
        expected_bus_value &= 0xFFU;
        break;
    case Operation::sh:
        if ((state.effective_address & 1U) != 0U) return false;
        expected_mask = static_cast<std::uint8_t>(3U << (offset & 2U));
        expected_bus_value &= 0xFFFFU;
        break;
    case Operation::sw:
        if (offset != 0U) return false;
        expected_mask = 0x0FU;
        break;
    case Operation::swl:
        expected_address &= ~3U;
        expected_mask = offset == 0U ? 0x01U :
            offset == 1U ? 0x03U : offset == 2U ? 0x07U : 0x0FU;
        expected_bus_value = offset == 0U ? state.rt_value >> 24U :
            offset == 1U ? state.rt_value >> 16U :
            offset == 2U ? state.rt_value >> 8U : state.rt_value;
        break;
    case Operation::swr:
        expected_address &= ~3U;
        expected_mask = offset == 0U ? 0x0FU :
            offset == 1U ? 0x0EU : offset == 2U ? 0x0CU : 0x08U;
        expected_bus_value = offset == 0U ? state.rt_value :
            offset == 1U ? state.rt_value << 8U :
            offset == 2U ? state.rt_value << 16U : state.rt_value << 24U;
        break;
    default:
        return false;
    }
    if (address != expected_address || byte_enable != expected_mask ||
        bus_value != expected_bus_value)
        return false;

    state.effects.memory_write_valid = true;
    state.effects.memory_write_address = address;
    state.effects.memory_write_value = bus_value;
    state.effects.memory_write_byte_enable = byte_enable;
    state.effects.memory_write_operation = state.instruction.operation;
    return true;
}


 // Derive the exact lane-positioned W-buffer transaction from the captured
 // instruction snapshot. This is deliberately pure: it never reads live GPRs,
 // touches the bus, or enqueues a store.
 [[nodiscard]] constexpr auto stage_cpu_instruction_store_from_snapshot(
     CpuInstructionContinuation& state) noexcept -> bool {
     if (state.phase != CpuInstructionContinuationPhase::ready_to_resume ||
         !state.result_valid || !state.effective_address_valid ||
         !is_store_operation(state.instruction.operation))
         return false;
     const auto address = state.effective_address;
     const auto offset = address & 3U;
     auto bus_address = address;
     auto bus_value = state.rt_value;
     std::uint8_t byte_enable = 0U;
     switch (state.instruction.operation) {
     case Operation::sb:
         byte_enable = static_cast<std::uint8_t>(1U << offset);
         bus_value &= 0xFFU;
         break;
     case Operation::sh:
         if ((address & 1U) != 0U) return false;
         byte_enable = static_cast<std::uint8_t>(3U << (offset & 2U));
         bus_value &= 0xFFFFU;
         break;
     case Operation::sw:
         if (offset != 0U) return false;
         byte_enable = 0x0FU;
         break;
     case Operation::swl:
         bus_address &= ~3U;
         byte_enable = offset == 0U ? 0x01U :
             offset == 1U ? 0x03U : offset == 2U ? 0x07U : 0x0FU;
         bus_value = offset == 0U ? state.rt_value >> 24U :
             offset == 1U ? state.rt_value >> 16U :
             offset == 2U ? state.rt_value >> 8U : state.rt_value;
         break;
     case Operation::swr:
         bus_address &= ~3U;
         byte_enable = offset == 0U ? 0x0FU :
             offset == 1U ? 0x0EU : offset == 2U ? 0x0CU : 0x08U;
         bus_value = offset == 0U ? state.rt_value :
             offset == 1U ? state.rt_value << 8U :
             offset == 2U ? state.rt_value << 16U : state.rt_value << 24U;
         break;
     default:
         return false;
     }
     return stage_cpu_instruction_memory_write(
         bus_address, bus_value, byte_enable, state);
 }

[[nodiscard]] constexpr auto stage_cpu_instruction_hilo_write(
    bool write_hi,
    std::uint32_t hi_value,
    bool write_lo,
    std::uint32_t lo_value,
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::ready_to_resume ||
        !state.result_valid || (!write_hi && !write_lo) ||
        state.effects.hi_write_valid || state.effects.lo_write_valid)
        return false;
    const auto operation = state.instruction.operation;
    const bool permits_hi = operation == Operation::mthi ||
        operation == Operation::mult || operation == Operation::multu ||
        operation == Operation::div || operation == Operation::divu;
    const bool permits_lo = operation == Operation::mtlo ||
        operation == Operation::mult || operation == Operation::multu ||
        operation == Operation::div || operation == Operation::divu;
    if ((write_hi && !permits_hi) || (write_lo && !permits_lo) ||
        (permits_hi != write_hi) || (permits_lo != write_lo))
        return false;
    state.effects.hi_write_valid = write_hi;
    state.effects.hi_value = hi_value;
    state.effects.lo_write_valid = write_lo;
    state.effects.lo_value = lo_value;
    return true;
}

[[nodiscard]] constexpr auto stage_cpu_instruction_cop0_write(
    std::uint8_t destination,
    std::uint32_t value,
    CpuInstructionContinuation& state) noexcept -> bool {
    const auto operation = state.instruction.operation;
    const bool is_mtc0 = operation == Operation::mtc0;
    const bool is_rfe = operation == Operation::rfe;
    const auto expected_destination = is_rfe
        ? std::uint8_t{12U} : state.instruction.coprocessor_register;
    if (state.phase != CpuInstructionContinuationPhase::ready_to_resume ||
        !state.result_valid || (!is_mtc0 && !is_rfe) ||
        destination != expected_destination ||
        destination >= 16U || state.effects.cop0_write_valid)
        return false;
    state.effects.cop0_write_valid = true;
    state.effects.cop0_destination = destination;
    state.effects.cop0_value = value;
    return true;
}

// Stage an exception as an exclusive terminal outcome. Normal instruction
// effects are discarded and cannot subsequently be published.
[[nodiscard]] constexpr auto stage_cpu_instruction_exception(
    std::uint8_t exception_code,
    bool interrupt,
    std::uint32_t old_status,
    std::uint32_t old_cause,
    std::uint32_t bad_vaddr,
    bool update_bad_vaddr,
    CpuInstructionContinuation& state,
    CpuInstructionExceptionClass exception_class =
        CpuInstructionExceptionClass::general,
    std::uint32_t debug_status_set_bits = 0U,
    bool branch_taken = false,
    std::uint32_t target_address = 0U) noexcept -> bool {
    if (state.phase == CpuInstructionContinuationPhase::idle ||
        state.phase == CpuInstructionContinuationPhase::exception_pending ||
        // Once any memory instruction is suspended, its transaction is
        // in flight. This applies to stores as well as loads: replacing a
        // suspended store with an exception would silently discard a guest
        // write that has already crossed the continuation boundary.
        (is_memory_access_operation(state.instruction.operation) &&
            state.phase != CpuInstructionContinuationPhase::captured) ||
        exception_code > 12U ||
        (exception_code != 0U && exception_code < 4U) ||
        (interrupt != (exception_code == 0U)) ||
        (exception_class != CpuInstructionExceptionClass::general &&
            exception_class != CpuInstructionExceptionClass::debug) ||
        (exception_class == CpuInstructionExceptionClass::debug &&
            (exception_code != 9U || interrupt || update_bad_vaddr ||
                (debug_status_set_bits & ~0x3FU) != 0U)) ||
        (exception_class == CpuInstructionExceptionClass::general &&
            debug_status_set_bits != 0U) ||
        (branch_taken && !state.in_delay_slot))
        return false;

    const bool address_error = exception_code == 4U || exception_code == 5U;
    if ((update_bad_vaddr && !address_error) ||
        (interrupt && ((old_status & 1U) == 0U ||
            (old_status & old_cause & 0x0000FF00U) == 0U)))
        return false;

    CpuInstructionException exception{};
    exception.valid = true;
    exception.interrupt = interrupt;
    exception.exception_class = exception_class;
    exception.code = exception_code;
    exception.branch_delay = state.in_delay_slot;
    exception.epc = state.in_delay_slot
        ? state.instruction_pc - 4U : state.instruction_pc;
    exception.bad_vaddr_valid = update_bad_vaddr;
    exception.bad_vaddr = bad_vaddr;
    exception.cause = old_cause & 0x0000FF00U;
    exception.cause |= static_cast<std::uint32_t>(exception_code) << 2U;
    if (exception.branch_delay) exception.cause |= 0x80000000U;
    exception.branch_taken = exception.branch_delay && branch_taken;
    exception.target_address_valid = exception.branch_taken;
    exception.target_address = exception.branch_taken ? target_address : 0U;
    if (exception.branch_taken) exception.cause |= 0x40000000U;
    exception.status = (old_status & ~0x3FU) |
        ((old_status << 2U) & 0x3FU);
    const bool bev = (old_status & (1U << 22U)) != 0U;
    exception.vector_pc = exception_class == CpuInstructionExceptionClass::debug
        ? (bev ? 0xBFC00140U : 0x80000040U)
        : (bev ? 0xBFC00180U : 0x80000080U);
    exception.vector_next_pc = exception.vector_pc + 4U;
    exception.debug_status_set_bits = debug_status_set_bits;

    state.effects = {};
    state.exception = exception;
    state.phase = CpuInstructionContinuationPhase::exception_pending;
    return true;
}

// Transfers a staged exception exactly once. No normal instruction effects
// are returned; the caller applies the COP0 and PC fields atomically.
[[nodiscard]] constexpr auto take_cpu_instruction_exception(
    CpuInstructionException& output,
    CpuInstructionContinuation& state) noexcept -> bool {
    if (state.phase != CpuInstructionContinuationPhase::exception_pending ||
        !state.exception.valid)
        return false;
    output = state.exception;
    state = {};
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
    const auto operation = state.instruction.operation;
    const bool requires_hi = operation == Operation::mthi ||
        operation == Operation::mult || operation == Operation::multu ||
        operation == Operation::div || operation == Operation::divu;
    const bool requires_lo = operation == Operation::mtlo ||
        operation == Operation::mult || operation == Operation::multu ||
        operation == Operation::div || operation == Operation::divu;
    if (requires_hi != state.effects.hi_write_valid ||
        requires_lo != state.effects.lo_write_valid ||
        ((operation == Operation::mtc0 || operation == Operation::rfe) !=
            state.effects.cop0_write_valid) ||
        is_store_operation(operation) != state.effects.memory_write_valid)
        return false;
    output = state.effects;
    state = {};
    return true;
}

// Legacy discard path. It may only consume a continuation that satisfies
// the same complete-effect requirements as the one-shot publication API.
[[nodiscard]] constexpr auto consume_cpu_instruction_continuation(
    CpuInstructionContinuation& state) noexcept -> bool {
    CpuInstructionContinuationEffects discarded{};
    return take_cpu_instruction_continuation_effects(discarded, state);
}

[[nodiscard]] constexpr auto cancel_cpu_instruction_continuation(
    CpuInstructionContinuation& state) noexcept -> bool {
    // A sampled load represents an irreversible memory/device read. A
    // suspended store is also in flight: cancelling it would silently drop
    // a guest write whose operands and address have already been captured.
    if (state.phase == CpuInstructionContinuationPhase::idle ||
        state.phase == CpuInstructionContinuationPhase::exception_pending ||
        (state.phase == CpuInstructionContinuationPhase::suspended &&
            is_memory_access_operation(state.instruction.operation)) ||
        state.sample_valid || state.result_valid)
        return false;
    state = {};
    return true;
}

} // namespace nemesis::mips
