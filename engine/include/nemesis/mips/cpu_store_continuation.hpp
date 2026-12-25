#pragma once

#include <nemesis/mips/instruction.hpp>
#include <nemesis/mips/write_queue.hpp>

#include <cstdint>

namespace nemesis::mips {

// Store continuation has a stricter lifecycle than the generic instruction
// continuation: after enqueue, the guest store is irrevocably published and
// must never be cancelled or enqueued a second time.
enum class CpuStoreContinuationPhase : std::uint8_t {
    idle,
    captured,
    validated,
    payload_staged,
    enqueued,
    retired
};

// Architectural state that must remain unchanged while a store is waiting
// for a W-buffer slot. This is deliberately separate from the queue entry:
// it guards the not-yet-published guest instruction, not the lifetime of RAM
// retirement after publication.
// Only Status bits that change store execution semantics are guarded. Interrupt
// enable/mask and unrelated status bits may legitimately change while waiting.
inline constexpr std::uint32_t cpu_store_architectural_status_mask =
    (1U << 16U) | (1U << 1U); // IsC and current privilege mode (KUc).

struct CpuStoreArchitecturalGuard final {
    std::uint32_t pc{};
    std::uint32_t next_pc{};
    std::uint32_t cop0_status{};
    std::uint32_t pending_load_value{};
    std::uint8_t pending_load_register{};
    bool in_delay_slot{};
    bool delay_slot_branch_taken{};
    std::uint32_t delay_slot_target_address{};
    bool pending_load_valid{};
    bool valid{};
};

struct CpuStoreContinuationState final {
    CpuStoreContinuationPhase phase{CpuStoreContinuationPhase::idle};
    DecodedInstruction instruction{};
    std::uint32_t instruction_pc{};
    std::uint32_t next_pc{};
    std::uint32_t effective_address{};
    std::uint32_t rs_value{};
    std::uint32_t rt_value{};
    std::uint32_t bus_address{};
    std::uint32_t bus_value{};
    std::uint8_t byte_enable{};
    bool in_delay_slot{};
    std::uint64_t queue_entry_id{};
    // Fetch latency is deferred with the instruction while W-buffer pressure
    // suspends it, then charged after the store has obtained a FIFO slot.
    std::uint32_t deferred_instruction_cycles{};
    CpuStoreArchitecturalGuard architectural_guard{};
};

[[nodiscard]] constexpr auto begin_cpu_store_continuation(
    const DecodedInstruction& instruction,
    std::uint32_t instruction_pc,
    std::uint32_t next_pc,
    bool in_delay_slot,
    std::uint32_t effective_address,
    std::uint32_t rs_value,
    std::uint32_t rt_value,
    CpuStoreContinuationState& state) noexcept -> bool {
    if (state.phase != CpuStoreContinuationPhase::idle ||
        !instruction.supported() || !is_store_operation(instruction.operation))
        return false;
    state = {};
    state.phase = CpuStoreContinuationPhase::captured;
    state.instruction = instruction;
    state.instruction_pc = instruction_pc;
    state.next_pc = next_pc;
    state.in_delay_slot = in_delay_slot;
    state.effective_address = effective_address;
    state.rs_value = rs_value;
    state.rt_value = rt_value;
    return true;
}

[[nodiscard]] constexpr auto validate_cpu_store_continuation(
    CpuStoreContinuationState& state) noexcept -> bool {
    if (state.phase != CpuStoreContinuationPhase::captured) return false;
    const auto address = state.effective_address;
    const auto operation = state.instruction.operation;
    if ((operation == Operation::sh && (address & 1U) != 0U) ||
        (operation == Operation::sw && (address & 3U) != 0U))
        return false;
    state.phase = CpuStoreContinuationPhase::validated;
    return true;
}

// Derive the exact lane-positioned W-buffer payload from the captured
// instruction and GPR snapshot. No live CPU registers or bus are consulted.
[[nodiscard]] constexpr auto stage_cpu_store_continuation_payload(
    CpuStoreContinuationState& state) noexcept -> bool {
    if (state.phase != CpuStoreContinuationPhase::validated) return false;
    const auto address = state.effective_address;
    const auto offset = address & 3U;
    auto bus_address = address;
    auto bus_value = state.rt_value;
    std::uint8_t byte_enable = 0U;
    switch (state.instruction.operation) {
    case Operation::sb:
        byte_enable = static_cast<std::uint8_t>(1U << offset);
        bus_value = (bus_value & 0xFFU) << (offset * 8U);
        break;
    case Operation::sh:
        byte_enable = static_cast<std::uint8_t>(3U << (offset & 2U));
        bus_value = (bus_value & 0xFFFFU) << ((offset & 2U) * 8U);
        break;
    case Operation::sw:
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
    state.bus_address = bus_address;
    state.bus_value = bus_value;
    state.byte_enable = byte_enable;
    state.phase = CpuStoreContinuationPhase::payload_staged;
    return true;
}

[[nodiscard]] constexpr auto mark_cpu_store_continuation_enqueued(
    std::uint64_t queue_entry_id,
    CpuStoreContinuationState& state) noexcept -> bool {
    if (state.phase != CpuStoreContinuationPhase::payload_staged ||
        queue_entry_id == 0U)
        return false;
    state.queue_entry_id = queue_entry_id;
    state.phase = CpuStoreContinuationPhase::enqueued;
    return true;
}

[[nodiscard]] constexpr auto mark_cpu_store_continuation_retired(
    std::uint64_t queue_entry_id,
    CpuStoreContinuationState& state) noexcept -> bool {
    if (state.phase != CpuStoreContinuationPhase::enqueued ||
        queue_entry_id == 0U || queue_entry_id != state.queue_entry_id)
        return false;
    state.phase = CpuStoreContinuationPhase::retired;
    return true;
}

// Capture the delayed-load tuple and control-flow state at the point where
// the interpreter has already fetched/decoded the store. A waiting retry must
// not observe a later GPR or pending-load mutation as new store operands.
[[nodiscard]] constexpr auto capture_cpu_store_architectural_guard(
    std::uint32_t pc,
    std::uint32_t next_pc,
    bool in_delay_slot,
    bool delay_slot_branch_taken,
    std::uint32_t delay_slot_target_address,
    std::uint32_t cop0_status,
    bool pending_load_valid,
    std::uint8_t pending_load_register,
    std::uint32_t pending_load_value,
    CpuStoreContinuationState& state) noexcept -> bool {
    if (state.phase != CpuStoreContinuationPhase::captured &&
        state.phase != CpuStoreContinuationPhase::validated &&
        state.phase != CpuStoreContinuationPhase::payload_staged)
        return false;
    if ((pending_load_valid && pending_load_register == 0U) ||
        (!pending_load_valid &&
            (pending_load_register != 0U || pending_load_value != 0U)))
        return false;
    if (pc != state.instruction_pc || next_pc != state.next_pc ||
        in_delay_slot != state.in_delay_slot)
        return false;
    state.architectural_guard = CpuStoreArchitecturalGuard{
        pc, next_pc, cop0_status, pending_load_value, pending_load_register,
        in_delay_slot, delay_slot_branch_taken, delay_slot_target_address,
        pending_load_valid, true};
    return true;
}

// Compatibility overload for callers that do not model branch-delay target state.
[[nodiscard]] constexpr auto capture_cpu_store_architectural_guard(
    std::uint32_t pc, std::uint32_t next_pc, bool in_delay_slot,
    bool pending_load_valid, std::uint8_t pending_load_register,
    std::uint32_t pending_load_value,
    CpuStoreContinuationState& state) noexcept -> bool {
    return capture_cpu_store_architectural_guard(
        pc, next_pc, in_delay_slot, false, 0U, 0U, pending_load_valid,
        pending_load_register, pending_load_value, state);
}

// Validate the full architectural snapshot before a suspended store resumes.
// The caller supplies live source-register and delayed-load values; this pure
// guard performs no CPU reads and cannot accidentally refetch the instruction.
[[nodiscard]] constexpr auto cpu_store_architectural_guard_matches(
    const CpuStoreContinuationState& state,
    std::uint32_t pc,
    std::uint32_t next_pc,
    bool in_delay_slot,
    bool delay_slot_branch_taken,
    std::uint32_t delay_slot_target_address,
    std::uint32_t cop0_status,
    std::uint32_t rs_value,
    std::uint32_t rt_value,
    bool pending_load_valid,
    std::uint8_t pending_load_register,
    std::uint32_t pending_load_value) noexcept -> bool {
    const auto& guard = state.architectural_guard;
    return guard.valid &&
        (state.phase == CpuStoreContinuationPhase::captured ||
         state.phase == CpuStoreContinuationPhase::validated ||
         state.phase == CpuStoreContinuationPhase::payload_staged) &&
        pc == guard.pc && next_pc == guard.next_pc &&
        in_delay_slot == guard.in_delay_slot &&
        delay_slot_branch_taken == guard.delay_slot_branch_taken &&
        delay_slot_target_address == guard.delay_slot_target_address &&
        (cop0_status & cpu_store_architectural_status_mask) ==
            (guard.cop0_status & cpu_store_architectural_status_mask) &&
        rs_value == state.rs_value && rt_value == state.rt_value &&
        pending_load_valid == guard.pending_load_valid &&
        pending_load_register == guard.pending_load_register &&
        pending_load_value == guard.pending_load_value;
}

// Compatibility overload for tests and external callers that only model
// the original PC/next-PC/delay-slot boolean guard.
[[nodiscard]] constexpr auto cpu_store_architectural_guard_matches(
    const CpuStoreContinuationState& state,
    std::uint32_t pc, std::uint32_t next_pc, bool in_delay_slot,
    std::uint32_t rs_value, std::uint32_t rt_value,
    bool pending_load_valid, std::uint8_t pending_load_register,
    std::uint32_t pending_load_value) noexcept -> bool {
    return cpu_store_architectural_guard_matches(
        state, pc, next_pc, in_delay_slot, false, 0U,
        state.architectural_guard.cop0_status, rs_value, rt_value,
        pending_load_valid, pending_load_register, pending_load_value);
}

// Publish the staged payload to the architectural four-entry W-buffer
// and capture the exact FIFO identity in one operation. A full queue leaves
// the continuation in payload_staged so its owner can retry without
// recomputing the effective address or rereading source GPRs.
[[nodiscard]] constexpr auto publish_cpu_store_continuation(
    CpuWriteQueue& queue,
    CpuStoreContinuationState& state) noexcept -> bool {
    if (state.phase != CpuStoreContinuationPhase::payload_staged) return false;
    std::uint64_t entry_id = 0U;
    if (!queue.enqueue_with_id(
            state.bus_address, state.bus_value, state.byte_enable, entry_id))
        return false;
    // With a non-zero ID returned by enqueue_with_id and the phase checked
    // above, this transition is deterministic and cannot reject publication.
    return mark_cpu_store_continuation_enqueued(entry_id, state);
}

// Once publication succeeds, the guest instruction may complete and
// the single instruction-continuation slot can be reused. The W-buffer entry
// keeps its own stable identity and remains queued independently until FIFO
// retirement; do not hold this instruction slot for the lifetime of the RAM
// write.
[[nodiscard]] constexpr auto release_cpu_store_continuation_after_enqueue(
    CpuStoreContinuationState& state) noexcept -> bool {
    if (state.phase != CpuStoreContinuationPhase::enqueued ||
        state.queue_entry_id == 0U)
        return false;
    state = {};
    return true;
}

// Cancellation is legal only before publication to the W-buffer. Once
// enqueued, ownership remains with the queue until the matching entry retires.
[[nodiscard]] constexpr auto cancel_unpublished_cpu_store_continuation(
    CpuStoreContinuationState& state) noexcept -> bool {
    if (state.phase != CpuStoreContinuationPhase::captured &&
        state.phase != CpuStoreContinuationPhase::validated &&
        state.phase != CpuStoreContinuationPhase::payload_staged)
        return false;
    state = {};
    return true;
}

} // namespace nemesis::mips
