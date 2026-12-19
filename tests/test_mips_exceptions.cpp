#include <nemesis/mips/exception.hpp>
#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/interpreter.hpp>

#include <cstdint>

auto test_mips_exceptions() -> bool {
    using namespace nemesis::mips;
    constexpr std::uint32_t base = 0x80010000U;
    constexpr std::uint32_t normal_vector = 0x80000080U;
    constexpr std::uint32_t bev_vector = 0xBFC00180U;

    GuestMemory memory;
    CpuState state{};
    state.set_pc(base);
    state.set_next_pc(base + 4U);
    state.write_cop0(cop0_status, cop0_status_bev | 0x3FU);
    state.write_cop0(cop0_cause, 0x0000AB00U);
    if (memory.write32(base, 0x0000000CU) != MemoryAccess::success) return false;
    if (step_instruction(state, memory) != StepResult::exception_taken) return false;
    if (state.read_cop0(cop0_epc) != base ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (8U << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) != 0U ||
        (state.read_cop0(cop0_cause) & 0x0000FF00U) != 0x0000AB00U ||
        (state.read_cop0(cop0_status) & 0x3FU) != 0x3CU ||
        state.pc() != bev_vector || state.next_pc() != bev_vector + 4U ||
        state.in_delay_slot()) return false;

    // BREAK uses the same general vector and records exception code 9.
    state.reset();
    state.set_pc(base + 4U);
    state.set_next_pc(base + 8U);
    if (memory.write32(base + 4U, 0x0000000DU) != MemoryAccess::success) return false;
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != base + 4U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (9U << 2U)) return false;

    // Reserved encodings enter the non-BEV general exception vector.
    state.reset();
    state.set_pc(base + 8U);
    state.set_next_pc(base + 12U);
    if (memory.write32(base + 8U, 0xFC000000U) != MemoryAccess::success) return false;
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.pc() != normal_vector ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (10U << 2U)) return false;

    // Arithmetic overflow is precise: destination and PC are not committed.
    state.reset();
    state.set_pc(base + 12U);
    state.set_next_pc(base + 16U);
    state.write_gpr(8U, 0x7FFFFFFFU);
    if (memory.write32(base + 12U, 0x21080001U) != MemoryAccess::success) return false;
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != base + 12U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (12U << 2U) ||
        state.read_gpr(8U) != 0x7FFFFFFFU) return false;

    // Exception in a branch delay slot sets BD and points EPC at the branch.
    state.reset();
    state.set_pc(base + 16U);
    state.set_next_pc(base + 20U);
    if (memory.write32(base + 16U, 0x10000001U) != MemoryAccess::success ||
        memory.write32(base + 20U, 0x0000000CU) != MemoryAccess::success) return false;
    if (step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot()) return false;
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != base + 16U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U) return false;

    // Misaligned instruction fetch records BadVAddr and raises AdEL.
    state.reset();
    state.set_pc(base + 2U);
    state.set_next_pc(base + 6U);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_bad_vaddr) != base + 2U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (4U << 2U)) return false;

    // MFC0 has a delayed register write; MTC0 and RFE update COP0 state.
    state.reset();
    state.set_pc(base + 24U);
    state.set_next_pc(base + 28U);
    state.write_cop0(cop0_status, 0x3CU);
    if (memory.write32(base + 24U, 0x40086000U) != MemoryAccess::success ||
        memory.write32(base + 28U, 0x00000000U) != MemoryAccess::success) return false;
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(8U) != 0U || !state.has_pending_load()) return false;
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(8U) != 0x3CU || state.has_pending_load()) return false;

    state.set_pc(base + 32U);
    state.set_next_pc(base + 36U);
    state.write_gpr(9U, 0x00400001U);
    if (memory.write32(base + 32U, 0x40896000U) != MemoryAccess::success) return false;
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_cop0(cop0_status) != 0x00400001U) return false;

    state.set_pc(base + 36U);
    state.set_next_pc(base + 40U);
    state.write_cop0(cop0_status, 0x3CU);
    if (memory.write32(base + 36U, 0x42000010U) != MemoryAccess::success) return false;
    if (step_instruction(state, memory) != StepResult::executed ||
        (state.read_cop0(cop0_status) & 0x0FU) != 0x0FU) return false;

    // COP0 access from user mode raises Coprocessor Unusable.
    state.set_pc(base + 40U);
    state.set_next_pc(base + 44U);
    state.write_cop0(cop0_status, cop0_status_ku_current);
    if (memory.write32(base + 40U, 0x40086000U) != MemoryAccess::success) return false;
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (11U << 2U)) return false;

    return true;
}
