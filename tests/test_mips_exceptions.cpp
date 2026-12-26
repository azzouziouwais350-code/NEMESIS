#include <nemesis/mips/exception.hpp>
#include <nemesis/mips/cpu_load_transaction.hpp>
#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/interpreter.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <array>
#include <cstdint>
#include <iostream>

namespace {
struct CpuLoadReadProbe final {
    std::uint32_t value{};
    unsigned calls{};
    bool succeeds{true};
};

auto read_cpu_load_probe(void* context, std::uint32_t& value) noexcept -> bool {
    auto& probe = *static_cast<CpuLoadReadProbe*>(context);
    ++probe.calls;
    if (!probe.succeeds) return false;
    value = probe.value;
    return true;
}
} // namespace

auto test_mips_exceptions() -> bool {
    const auto fail = [](int line) noexcept {
        std::cerr << "[MIPS-EXCEPTION-TEST] failure at line " << line << "\n";
        return false;
    };
    using namespace nemesis::mips;
    constexpr std::uint32_t base = 0x80010000U;
    constexpr std::uint32_t normal_vector = 0x80000080U;
    constexpr std::uint32_t bev_vector = 0xBFC00180U;
    std::uint32_t word_value = 0U;

    GuestMemory memory;
    CpuState state{};
    state.set_pc(base);
    state.set_next_pc(base + 4U);
    state.write_cop0(cop0_status, cop0_status_bev | 0x3DU); // Supervisor mode; KUc must be clear for KSEG execution.
    state.write_cop0(cop0_cause, 0x0000AB00U);
    if (memory.write32(base, 0x0000000CU) != MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::exception_taken) return fail(__LINE__);
    if (state.read_cop0(cop0_epc) != base ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (8U << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) != 0U ||
        (state.read_cop0(cop0_cause) & 0x0000FF00U) != 0x0000AB00U ||
        (state.read_cop0(cop0_status) & 0x3FU) != 0x34U ||
        state.pc() != bev_vector || state.next_pc() != bev_vector + 4U ||
        state.in_delay_slot()) {
        std::cerr << "[MIPS-EXCEPTION-TEST] epc=0x" << std::hex
            << state.read_cop0(cop0_epc) << " cause=0x" << state.read_cop0(cop0_cause)
            << " status=0x" << state.read_cop0(cop0_status)
            << " pc=0x" << state.pc() << " next=0x" << state.next_pc()
            << " delay=" << state.in_delay_slot() << std::dec << "\\n";
        return fail(__LINE__);
    }

    // BREAK uses the same general vector and records exception code 9.
    state.reset();
    state.set_pc(base + 4U);
    state.set_next_pc(base + 8U);
    if (memory.write32(base + 4U, 0x0000000DU) != MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != base + 4U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (9U << 2U)) return fail(__LINE__);

    // A trapped PC breakpoint is recognized before execution and uses the
    // dedicated debug vector while preserving the ordinary BREAK path above.
    state.reset();
    constexpr std::uint32_t pc_break_address = base + 0x20U;
    state.set_pc(pc_break_address);
    state.set_next_pc(pc_break_address + 4U);
    state.write_gpr(8U, 0x12345678U);
    state.write_cop0(cop0_bpc, pc_break_address);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(pc_break_address, 0x24080007U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.pc() != 0x80000040U ||
        state.read_cop0(cop0_epc) != pc_break_address ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (9U << 2U) ||
        (state.read_cop0(cop0_dcic) & (cop0_dcic_db | cop0_dcic_pc)) !=
            (cop0_dcic_db | cop0_dcic_pc) ||
        state.read_gpr(8U) != 0x12345678U)
        return fail(__LINE__);

    // With TR clear, a matching PC breakpoint sets status flags but does not
    // prevent the fetched instruction from executing.
    state.reset();
    state.set_pc(pc_break_address);
    state.set_next_pc(pc_break_address + 4U);
    state.write_cop0(cop0_bpc, pc_break_address + 3U);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFCU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_kd);
    if (memory.write32(pc_break_address, 0x24080009U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(8U) != 9U ||
        state.pc() != pc_break_address + 4U ||
        (state.read_cop0(cop0_dcic) & (cop0_dcic_db | cop0_dcic_pc)) !=
            (cop0_dcic_db | cop0_dcic_pc))
        return fail(__LINE__);

    // KD/UD are selected by the address segment, not merely by current mode.
    state.reset();
    state.set_pc(pc_break_address);
    state.set_next_pc(pc_break_address + 4U);
    state.write_cop0(cop0_bpc, pc_break_address);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_ud | cop0_dcic_tr);
    if (memory.write32(pc_break_address, 0x2408000BU) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(8U) != 11U ||
        (state.read_cop0(cop0_dcic) & (cop0_dcic_db | cop0_dcic_pc)) != 0U)
        return fail(__LINE__);

    // A PC breakpoint in a delay slot reports the branch as EPC and sets BD.
    state.reset();
    constexpr std::uint32_t pc_branch_address = base + 0x40U;
    state.set_pc(pc_branch_address);
    state.set_next_pc(pc_branch_address + 4U);
    state.write_cop0(cop0_bpc, pc_branch_address + 4U);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(pc_branch_address, 0x10000002U) != MemoryAccess::success ||
        memory.write32(pc_branch_address + 4U, 0x2408000DU) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != pc_branch_address ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != pc_branch_address + 12U ||
        state.read_gpr(8U) != 0U)
        return fail(__LINE__);

    // A not-taken branch sets BD but not BT and leaves TAR unchanged.
    state.reset();
    state.set_pc(pc_branch_address);
    state.set_next_pc(pc_branch_address + 4U);
    state.write_cop0(cop0_tar, 0xCAFEBABEU);
    state.write_cop0(cop0_bpc, pc_branch_address + 4U);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(pc_branch_address, 0x14000002U) != MemoryAccess::success ||
        memory.write32(pc_branch_address + 4U, 0x2408000FU) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != pc_branch_address ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) != 0U ||
        state.read_cop0(cop0_tar) != 0xCAFEBABEU)
        return fail(__LINE__);

    // General exceptions in a taken branch delay slot also publish BT and TAR.
    state.reset();
    state.set_pc(pc_branch_address);
    state.set_next_pc(pc_branch_address + 4U);
    if (memory.write32(pc_branch_address, 0x10000002U) != MemoryAccess::success ||
        memory.write32(pc_branch_address + 4U, 0x0000000CU) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != pc_branch_address ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != pc_branch_address + 12U)
        return fail(__LINE__);

    // A reserved instruction in a taken branch delay slot must use
    // the RI exception code and preserve the branch-delay metadata.
    state.reset();
    state.set_pc(pc_branch_address);
    state.set_next_pc(pc_branch_address + 4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    state.write_gpr(10U, 0xA5A5A5A5U);
    if (memory.write32(pc_branch_address, 0x10000002U) !=
            MemoryAccess::success ||
        memory.write32(pc_branch_address + 4U, 0xFFFFFFFFU) !=
            MemoryAccess::success || // Reserved R3000A instruction
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != pc_branch_address ||
        (state.read_cop0(cop0_cause) & 0x7CU) !=
            (static_cast<std::uint32_t>(ExceptionCode::reserved_instruction) << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != pc_branch_address + 12U ||
        state.read_gpr(10U) != 0xA5A5A5A5U ||
        state.pc() != bev_vector)
        return fail(__LINE__);

    // A known SPECIAL opcode with a non-zero reserved source field is
    // also RI (not an executable SLL) when it occupies a taken delay slot.
    // This exercises decoder field validation through the exception pipeline.
    state.reset();
    state.set_pc(pc_branch_address);
    state.set_next_pc(pc_branch_address + 4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    state.write_gpr(1U, 0x13579BDFU);
    if (memory.write32(pc_branch_address, 0x10000002U) !=
            MemoryAccess::success ||
        memory.write32(pc_branch_address + 4U, 0x00200000U) !=
            MemoryAccess::success || // SLL with reserved rs field != 0
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != pc_branch_address ||
        (state.read_cop0(cop0_cause) & 0x7CU) !=
            (static_cast<std::uint32_t>(ExceptionCode::reserved_instruction) << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != pc_branch_address + 12U ||
        state.read_gpr(1U) != 0x13579BDFU ||
        state.pc() != bev_vector)
        return fail(__LINE__);

    // BREAK in a taken branch delay slot is a general breakpoint
    // exception (not a debug-vector breakpoint) and retains BD/BT/TAR.
    state.reset();
    state.set_pc(pc_branch_address);
    state.set_next_pc(pc_branch_address + 4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    if (memory.write32(pc_branch_address, 0x10000002U) !=
            MemoryAccess::success ||
        memory.write32(pc_branch_address + 4U, 0x0000000DU) !=
            MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != pc_branch_address ||
        (state.read_cop0(cop0_cause) & 0x7CU) !=
            (static_cast<std::uint32_t>(ExceptionCode::breakpoint) << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != pc_branch_address + 12U ||
        state.pc() != bev_vector)
        return fail(__LINE__);

    // Unsupported PS1 LWC0 in a taken branch delay slot raises CpU
    // before effective-address translation and retains branch metadata.
    state.reset();
    state.set_pc(pc_branch_address);
    state.set_next_pc(pc_branch_address + 4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    state.write_gpr(1U, 0x80000001U); // Misaligned address must not become AdEL.
    if (memory.write32(pc_branch_address, 0x10000002U) !=
            MemoryAccess::success ||
        memory.write32(pc_branch_address + 4U, 0xC0200000U) !=
            MemoryAccess::success || // LWC0 r0, 0(r1)
        step_instruction(state, memory) != StepResult::executed ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != pc_branch_address ||
        (state.read_cop0(cop0_cause) & 0x7CU) !=
            (static_cast<std::uint32_t>(ExceptionCode::coprocessor_unusable) << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != pc_branch_address + 12U ||
        state.read_cop0(cop0_bad_vaddr) != 0U ||
        state.pc() != bev_vector)
        return fail(__LINE__);

    // BLTZAL publishes its link before the delay slot. If that delay
    // slot traps, the link remains architecturally visible to the handler.
    state.reset();
    state.set_pc(pc_branch_address);
    state.set_next_pc(pc_branch_address + 4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    state.write_gpr(8U, 0xFFFFFFFFU);
    state.write_gpr(31U, 0xDEADBEEFU);
    if (memory.write32(pc_branch_address, 0x05100002U) !=
            MemoryAccess::success || // BLTZAL r8, +2
        memory.write32(pc_branch_address + 4U, 0x0000000CU) !=
            MemoryAccess::success || // SYSCALL in delay slot
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        state.read_gpr(31U) != pc_branch_address + 8U ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_gpr(31U) != pc_branch_address + 8U ||
        state.read_cop0(cop0_epc) != pc_branch_address ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (8U << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != pc_branch_address + 12U ||
        state.pc() != bev_vector)
        return fail(__LINE__);

    // An untaken BGEZAL still links, but its delay-slot exception must
    // retain the not-taken branch outcome and leave TAR untouched.
    state.reset();
    state.set_pc(pc_branch_address);
    state.set_next_pc(pc_branch_address + 4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    state.write_cop0(cop0_tar, 0xCAFEBABEU);
    state.write_gpr(8U, 0xFFFFFFFFU);
    state.write_gpr(31U, 0xDEADBEEFU);
    if (memory.write32(pc_branch_address, 0x05110002U) !=
            MemoryAccess::success || // BGEZAL r8, +2 (not taken)
        memory.write32(pc_branch_address + 4U, 0x0000000CU) !=
            MemoryAccess::success || // SYSCALL in delay slot
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        state.read_gpr(31U) != pc_branch_address + 8U ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_gpr(31U) != pc_branch_address + 8U ||
        state.read_cop0(cop0_epc) != pc_branch_address ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (8U << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) != 0U ||
        state.read_cop0(cop0_tar) != 0xCAFEBABEU ||
        state.pc() != bev_vector)
        return fail(__LINE__);

    // Signed arithmetic overflow in a branch delay slot must enter the
    // ordinary overflow exception path, retain BD/BT/TAR, and not commit rd.
    state.reset();
    state.set_pc(pc_branch_address);
    state.set_next_pc(pc_branch_address + 4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    state.write_gpr(8U, 0x7FFFFFFFU);
    state.write_gpr(9U, 1U);
    state.write_gpr(10U, 0xA5A5A5A5U);
    if (memory.write32(pc_branch_address, 0x10000002U) !=
            MemoryAccess::success ||
        memory.write32(pc_branch_address + 4U, 0x01095020U) !=
            MemoryAccess::success || // ADD r10, r8, r9 (signed overflow)
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != pc_branch_address ||
        (state.read_cop0(cop0_cause) & 0x7CU) !=
            (static_cast<std::uint32_t>(ExceptionCode::overflow) << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != pc_branch_address + 12U ||
        state.read_gpr(10U) != 0xA5A5A5A5U ||
        state.pc() != bev_vector || state.next_pc() != bev_vector + 4U)
        return fail(__LINE__);

    // A misaligned load in a taken branch delay slot must report AdEL,
    // preserve the branch metadata, and publish the faulting effective address.
    state.reset();
    constexpr std::uint32_t delay_address_error_pc = base + 0x2C0U;
    constexpr std::uint32_t delay_bad_vaddr = 0x80020001U;
    state.set_pc(delay_address_error_pc);
    state.set_next_pc(delay_address_error_pc + 4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    state.write_cop0(cop0_bad_vaddr, 0xCAFEBABEU);
    state.write_gpr(1U, delay_bad_vaddr);
    state.write_gpr(10U, 0xA5A5A5A5U);
    if (memory.write32(delay_address_error_pc, 0x10000002U) !=
            MemoryAccess::success ||
        memory.write32(delay_address_error_pc + 4U, 0x8C2A0000U) !=
            MemoryAccess::success || // LW r10, 0(r1), misaligned
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != delay_address_error_pc ||
        (state.read_cop0(cop0_cause) & 0x7CU) !=
            (static_cast<std::uint32_t>(ExceptionCode::address_error_load) << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != delay_address_error_pc + 12U ||
        state.read_cop0(cop0_bad_vaddr) != delay_bad_vaddr ||
        state.read_gpr(10U) != 0xA5A5A5A5U ||
        state.pc() != bev_vector)
        return fail(__LINE__);

    // A misaligned store in a taken branch delay slot raises AdES before
    // publishing any memory write, while retaining BD/BT/TAR and BadVAddr.
    state.reset();
    constexpr std::uint32_t delay_store_error_pc = base + 0x2D0U;
    constexpr std::uint32_t delay_store_bad_vaddr = 0x80020002U;
    constexpr std::uint32_t delay_store_target = 0x80020000U;
    state.set_pc(delay_store_error_pc);
    state.set_next_pc(delay_store_error_pc + 4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    state.write_cop0(cop0_bad_vaddr, 0xCAFEBABEU);
    state.write_gpr(1U, delay_store_bad_vaddr);
    state.write_gpr(10U, 0xDEADBEEFU);
    if (memory.write32(delay_store_error_pc, 0x10000002U) !=
            MemoryAccess::success ||
        memory.write32(delay_store_error_pc + 4U, 0xAC2A0000U) !=
            MemoryAccess::success || // SW r10, 0(r1), misaligned
        memory.write32(delay_store_target, 0x12345678U) !=
            MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != delay_store_error_pc ||
        (state.read_cop0(cop0_cause) & 0x7CU) !=
            (static_cast<std::uint32_t>(ExceptionCode::address_error_store) << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != delay_store_error_pc + 12U ||
        state.read_cop0(cop0_bad_vaddr) != delay_store_bad_vaddr ||
        memory.read32(delay_store_target, word_value) != MemoryAccess::success ||
        word_value != 0x12345678U || state.pc() != bev_vector)
        return fail(__LINE__);

    constexpr std::uint32_t simultaneous_watched_address = 0x80020000U;
    // When PC and data breakpoints match the same opcode, PC wins first.
    // Retrying after the handler disables only PCE must then expose the data break.
    state.reset();
    constexpr std::uint32_t simultaneous_break_pc = base + 0x2E0U;
    state.set_pc(simultaneous_break_pc);
    state.set_next_pc(simultaneous_break_pc + 4U);
    state.write_gpr(1U, simultaneous_watched_address);
    state.write_gpr(8U, 0xA5A5A5A5U);
    state.write_cop0(cop0_bpc, simultaneous_break_pc);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_bda, simultaneous_watched_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_dae |
        cop0_dcic_dr | cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(simultaneous_break_pc, 0x8C280000U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != simultaneous_break_pc ||
        (state.read_cop0(cop0_dcic) &
            (cop0_dcic_db | cop0_dcic_pc)) !=
            (cop0_dcic_db | cop0_dcic_pc) ||
        (state.read_cop0(cop0_dcic) &
            (cop0_dcic_da | cop0_dcic_read)) != 0U ||
        state.read_gpr(8U) != 0xA5A5A5A5U || state.has_pending_load())
        return fail(__LINE__);

    // Model the debug handler disabling PCE and returning to the load.
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_dae | cop0_dcic_dr |
        cop0_dcic_kd | cop0_dcic_tr);
    state.set_pc(simultaneous_break_pc);
    state.set_next_pc(simultaneous_break_pc + 4U);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != simultaneous_break_pc ||
        (state.read_cop0(cop0_dcic) &
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_read)) !=
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_read) ||
        state.read_gpr(8U) != 0xA5A5A5A5U || state.has_pending_load())
        return fail(__LINE__);

    // A data-read breakpoint traps before a load can publish its delayed
    // register result.
    state.reset();
    constexpr std::uint32_t data_read_pc = base + 0x300U;
    constexpr std::uint32_t watched_address = 0x80020000U;
    state.set_pc(data_read_pc);
    state.set_next_pc(data_read_pc + 4U);
    state.write_gpr(1U, watched_address);
    state.write_gpr(8U, 0xA5A5A5A5U);
    state.write_cop0(cop0_bda, watched_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_dae | cop0_dcic_dr |
        cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(data_read_pc, 0x8C280000U) != MemoryAccess::success ||
        memory.write32(watched_address, 0x12345678U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.pc() != 0x80000040U ||
        state.read_cop0(cop0_epc) != data_read_pc ||
        (state.read_cop0(cop0_dcic) &
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_read)) !=
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_read) ||
        state.read_gpr(8U) != 0xA5A5A5A5U ||
        state.has_pending_load())
        return fail(__LINE__);

    // A data breakpoint reports PC-break status when BPC matches one of
    // the next three sequential opcode addresses, without fetching them.
    for (std::uint32_t distance = 1U; distance <= 4U; ++distance) {
        state.reset();
        constexpr std::uint32_t lookahead_pc = base + 0x340U;
        constexpr std::uint32_t lookahead_data = 0x80020000U;
        state.set_pc(lookahead_pc);
        state.set_next_pc(lookahead_pc + 4U);
        state.write_gpr(1U, lookahead_data);
        state.write_cop0(cop0_bpc, lookahead_pc + distance * 4U);
        state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
        state.write_cop0(cop0_bda, lookahead_data);
        state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
        state.write_cop0(cop0_dcic,
            cop0_dcic_de | cop0_dcic_pce | cop0_dcic_dae |
            cop0_dcic_dr | cop0_dcic_kd | cop0_dcic_tr);
        if (memory.write32(lookahead_pc, 0x8C280000U) != MemoryAccess::success ||
            memory.write32(lookahead_data, 0x76543210U) != MemoryAccess::success ||
            step_instruction(state, memory) != StepResult::exception_taken)
            return fail(__LINE__);
        const auto expected_status = cop0_dcic_db | cop0_dcic_da |
            cop0_dcic_read |
            (distance <= 3U ? cop0_dcic_pc : 0U);
        if ((state.read_cop0(cop0_dcic) &
                (cop0_dcic_db | cop0_dcic_da | cop0_dcic_read | cop0_dcic_pc)) !=
                expected_status ||
            state.read_cop0(cop0_epc) != lookahead_pc ||
            state.read_gpr(8U) != 0U || state.has_pending_load())
            return fail(__LINE__);
    }

    // A data-write breakpoint traps before a store reaches GuestMemory.
    state.reset();
    constexpr std::uint32_t data_write_pc = base + 0x320U;
    state.set_pc(data_write_pc);
    state.set_next_pc(data_write_pc + 4U);
    state.write_gpr(1U, watched_address);
    state.write_gpr(8U, 0xDEADBEEFU);
    state.write_cop0(cop0_bda, watched_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_dae | cop0_dcic_dw |
        cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(data_write_pc, 0xAC280000U) != MemoryAccess::success ||
        memory.write32(watched_address, 0xCAFEBABEU) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        (state.read_cop0(cop0_dcic) &
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_write)) !=
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_write) ||
        memory.read32(watched_address, word_value) != MemoryAccess::success ||
        word_value != 0xCAFEBABEU)
        return fail(__LINE__);

    // Alignment faults take precedence over data watchpoints. A watched
    // misaligned LW must report AdEL, not a debug data-read breakpoint.
    state.reset();
    constexpr std::uint32_t watched_misaligned_load = 0x80020001U;
    constexpr std::uint32_t misaligned_load_pc = base + 0x3A0U;
    state.set_pc(misaligned_load_pc);
    state.set_next_pc(misaligned_load_pc + 4U);
    state.write_gpr(1U, watched_misaligned_load);
    state.write_cop0(cop0_bda, watched_misaligned_load);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_dae | cop0_dcic_dr |
        cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(misaligned_load_pc, 0x8C280000U) !=
            MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (4U << 2U) ||
        state.read_cop0(cop0_bad_vaddr) != watched_misaligned_load ||
        (state.read_cop0(cop0_dcic) &
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_read)) != 0U)
        return fail(__LINE__);

    // The corresponding misaligned SW must report AdES before the data-write
    // comparator can publish DB/DA/WRITE or allow a memory transaction.
    state.reset();
    constexpr std::uint32_t watched_misaligned_store = 0x80020002U;
    constexpr std::uint32_t misaligned_store_pc = base + 0x3C0U;
    state.set_pc(misaligned_store_pc);
    state.set_next_pc(misaligned_store_pc + 4U);
    state.write_gpr(1U, watched_misaligned_store);
    state.write_gpr(8U, 0xDEADBEEFU);
    state.write_cop0(cop0_bda, watched_misaligned_store);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_dae | cop0_dcic_dw |
        cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(misaligned_store_pc, 0xAC280000U) !=
            MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (5U << 2U) ||
        state.read_cop0(cop0_bad_vaddr) != watched_misaligned_store ||
        (state.read_cop0(cop0_dcic) &
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_write)) != 0U)
        return fail(__LINE__);

    // The same alignment-before-watchpoint priority must hold in a
    // taken branch delay slot, without losing BD/BT/TAR exception metadata.
    state.reset();
    constexpr std::uint32_t watched_delay_load_pc = base + 0x3E0U;
    constexpr std::uint32_t watched_delay_load_address = 0x80020001U;
    state.set_pc(watched_delay_load_pc);
    state.set_next_pc(watched_delay_load_pc + 4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    state.write_gpr(1U, watched_delay_load_address);
    state.write_cop0(cop0_bda, watched_delay_load_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_dae | cop0_dcic_dr |
        cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(watched_delay_load_pc, 0x10000002U) !=
            MemoryAccess::success ||
        memory.write32(watched_delay_load_pc + 4U, 0x8C280000U) !=
            MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != watched_delay_load_pc ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (4U << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != watched_delay_load_pc + 12U ||
        state.read_cop0(cop0_bad_vaddr) != watched_delay_load_address ||
        (state.read_cop0(cop0_dcic) &
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_read)) != 0U)
        return fail(__LINE__);

    // A watched misaligned store in the same position must likewise raise
    // AdES before the comparator can report a data-write breakpoint.
    state.reset();
    constexpr std::uint32_t watched_delay_store_pc = base + 0x400U;
    constexpr std::uint32_t watched_delay_store_address = 0x80020002U;
    state.set_pc(watched_delay_store_pc);
    state.set_next_pc(watched_delay_store_pc + 4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    state.write_gpr(1U, watched_delay_store_address);
    state.write_gpr(8U, 0xDEADBEEFU);
    state.write_cop0(cop0_bda, watched_delay_store_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_dae | cop0_dcic_dw |
        cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(watched_delay_store_pc, 0x10000002U) !=
            MemoryAccess::success ||
        memory.write32(watched_delay_store_pc + 4U, 0xAC280000U) !=
            MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != watched_delay_store_pc ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (5U << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != watched_delay_store_pc + 12U ||
        state.read_cop0(cop0_bad_vaddr) != watched_delay_store_address ||
        (state.read_cop0(cop0_dcic) &
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_write)) != 0U)
        return fail(__LINE__);

    // A user-mode access to KSEG raises the architectural address error;
    // KD must not convert that privilege fault into a data breakpoint.
    state.reset();
    constexpr std::uint32_t user_code_pc = 0x00010000U;
    state.set_pc(user_code_pc);
    state.set_next_pc(user_code_pc + 4U);
    state.write_cop0(cop0_status, cop0_status_ku_current);
    state.write_gpr(1U, watched_address);
    state.write_cop0(cop0_bda, watched_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_dae | cop0_dcic_dr |
        cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(user_code_pc, 0x8C280000U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (4U << 2U) ||
        state.read_cop0(cop0_bad_vaddr) != watched_address ||
        (state.read_cop0(cop0_dcic) &
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_read)) != 0U)
        return fail(__LINE__);

    // With TR clear, a matching data breakpoint records DB/DA/READ.
    // A PC breakpoint in the next-three-opcode window is recorded as well,
    // while the load still completes normally.
    state.reset();
    constexpr std::uint32_t data_status_pc = base + 0x340U;
    state.set_pc(data_status_pc);
    state.set_next_pc(data_status_pc + 4U);
    state.write_gpr(1U, watched_address);
    state.write_cop0(cop0_bpc, data_status_pc + 8U);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_bda, watched_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_dae |
        cop0_dcic_dr | cop0_dcic_kd);
    if (memory.write32(data_status_pc, 0x8C280000U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.has_pending_load() ||
        state.pending_load_register() != 8U ||
        state.pending_load_value() != 0xCAFEBABEU ||
        (state.read_cop0(cop0_dcic) &
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_read | cop0_dcic_pc)) !=
            (cop0_dcic_db | cop0_dcic_da | cop0_dcic_read | cop0_dcic_pc))
        return fail(__LINE__);

    // A data breakpoint in a taken branch delay slot records BD, BT and TAR.
    state.reset();
    constexpr std::uint32_t data_delay_pc = base + 0x360U;
    state.set_pc(data_delay_pc);
    state.set_next_pc(data_delay_pc + 4U);
    state.write_gpr(1U, watched_address);
    // BEQ at data_delay_pc targets data_delay_pc + 12. While its delay-slot
    // load executes, the dynamic look-ahead window begins at that target;
    // data_delay_pc + 20 is therefore the third candidate.
    state.write_cop0(cop0_bpc, data_delay_pc + 20U);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_bda, watched_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_dae |
        cop0_dcic_dr | cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(data_delay_pc, 0x10000002U) != MemoryAccess::success ||
        memory.write32(data_delay_pc + 4U, 0x8C280000U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != data_delay_pc ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != data_delay_pc + 12U ||
        (state.read_cop0(cop0_dcic) & cop0_dcic_pc) == 0U)
        return fail(__LINE__);

    // An absolute J redirect supplies the dynamic successor used by
    // the delay-slot data-break look-ahead window.
    state.reset();
    constexpr std::uint32_t jump_pc = base + 0x3A0U;
    constexpr std::uint32_t jump_target = base + 0x440U;
    state.set_pc(jump_pc);
    state.set_next_pc(jump_pc + 4U);
    state.write_gpr(1U, watched_address);
    state.write_cop0(cop0_bpc, jump_target + 8U);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_bda, watched_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_dae |
        cop0_dcic_dr | cop0_dcic_kd | cop0_dcic_tr);
    const auto jump_instruction = 0x08000000U |
        ((jump_target >> 2U) & 0x03FFFFFFU);
    if (memory.write32(jump_pc, jump_instruction) != MemoryAccess::success ||
        memory.write32(jump_pc + 4U, 0x8C280000U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != jump_pc ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != jump_target ||
        (state.read_cop0(cop0_dcic) & cop0_dcic_pc) == 0U)
        return fail(__LINE__);

    // JR uses the captured register target, not a sequential PC estimate.
    state.reset();
    constexpr std::uint32_t jump_register_pc = base + 0x3C0U;
    constexpr std::uint32_t jump_register_target = base + 0x480U;
    state.set_pc(jump_register_pc);
    state.set_next_pc(jump_register_pc + 4U);
    state.write_gpr(1U, watched_address);
    state.write_gpr(5U, jump_register_target);
    state.write_cop0(cop0_bpc, jump_register_target + 8U);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_bda, watched_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_dae |
        cop0_dcic_dr | cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(jump_register_pc, 0x00A00008U) != MemoryAccess::success ||
        memory.write32(jump_register_pc + 4U, 0x8C280000U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != jump_register_pc ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != jump_register_target ||
        (state.read_cop0(cop0_dcic) & cop0_dcic_pc) == 0U)
        return fail(__LINE__);

    // JAL must use its redirected target for the same delay-slot window.
    state.reset();
    constexpr std::uint32_t jal_pc = base + 0x3E0U;
    constexpr std::uint32_t jal_target = base + 0x4C0U;
    state.set_pc(jal_pc);
    state.set_next_pc(jal_pc + 4U);
    state.write_gpr(1U, watched_address);
    state.write_cop0(cop0_bpc, jal_target + 4U);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_bda, watched_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_dae |
        cop0_dcic_dr | cop0_dcic_kd | cop0_dcic_tr);
    const auto jal_instruction = 0x0C000000U |
        ((jal_target >> 2U) & 0x03FFFFFFU);
    if (memory.write32(jal_pc, jal_instruction) != MemoryAccess::success ||
        memory.write32(jal_pc + 4U, 0x8C280000U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() || state.read_gpr(31U) != jal_pc + 8U ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != jal_pc ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != jal_target ||
        (state.read_cop0(cop0_dcic) & cop0_dcic_pc) == 0U)
        return fail(__LINE__);

    // JALR captures rs before writing rd and uses that target for look-ahead.
    state.reset();
    constexpr std::uint32_t jalr_pc = base + 0x400U;
    constexpr std::uint32_t jalr_target = base + 0x500U;
    state.set_pc(jalr_pc);
    state.set_next_pc(jalr_pc + 4U);
    state.write_gpr(1U, watched_address);
    state.write_gpr(5U, jalr_target);
    state.write_cop0(cop0_bpc, jalr_target + 4U);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_bda, watched_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_dae |
        cop0_dcic_dr | cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(jalr_pc, 0x00A0F809U) != MemoryAccess::success ||
        memory.write32(jalr_pc + 4U, 0x8C280000U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() || state.read_gpr(31U) != jalr_pc + 8U ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != jalr_pc ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) == 0U ||
        state.read_cop0(cop0_tar) != jalr_target ||
        (state.read_cop0(cop0_dcic) & cop0_dcic_pc) == 0U)
        return fail(__LINE__);

    // A not-taken branch delay slot advances the look-ahead window from
    // the fall-through PC, not from the branch target.
    state.reset();
    constexpr std::uint32_t data_not_taken_pc = base + 0x380U;
    state.set_pc(data_not_taken_pc);
    state.set_next_pc(data_not_taken_pc + 4U);
    state.write_gpr(1U, watched_address);
    state.write_cop0(cop0_bpc, data_not_taken_pc + 16U);
    state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
    state.write_cop0(cop0_bda, watched_address);
    state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_pce | cop0_dcic_dae |
        cop0_dcic_dr | cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(data_not_taken_pc, 0x14000002U) != MemoryAccess::success ||
        memory.write32(data_not_taken_pc + 4U, 0x8C280000U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != data_not_taken_pc ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_taken) != 0U ||
        state.read_cop0(cop0_tar) != 0U ||
        (state.read_cop0(cop0_dcic) & cop0_dcic_pc) == 0U)
        return fail(__LINE__);

    // Reserved encodings enter the non-BEV general exception vector.
    state.reset();
    state.set_pc(base + 8U);
    state.set_next_pc(base + 12U);
    if (memory.write32(base + 8U, 0xFC000000U) != MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.pc() != normal_vector ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (10U << 2U)) return fail(__LINE__);

    // Arithmetic overflow is precise: destination and PC are not committed.
    state.reset();
    state.set_pc(base + 12U);
    state.set_next_pc(base + 16U);
    state.write_gpr(8U, 0x7FFFFFFFU);
    if (memory.write32(base + 12U, 0x21080001U) != MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != base + 12U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (12U << 2U) ||
        state.read_gpr(8U) != 0x7FFFFFFFU) return fail(__LINE__);

    // ADD and SUB overflow use the same precise exception path as ADDI.
    state.reset();
    state.set_pc(base + 0x100U);
    state.set_next_pc(base + 0x104U);
    state.write_gpr(8U, 0x7FFFFFFFU);
    state.write_gpr(9U, 1U);
    state.write_gpr(10U, 0xA5A5A5A5U);
    if (memory.write32(base + 0x100U, 0x01095020U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != base + 0x100U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (12U << 2U) ||
        state.read_gpr(10U) != 0xA5A5A5A5U)
        return fail(__LINE__);

    state.reset();
    state.set_pc(base + 0x108U);
    state.set_next_pc(base + 0x10CU);
    state.write_gpr(8U, 0x80000000U);
    state.write_gpr(9U, 1U);
    state.write_gpr(10U, 0x5A5A5A5AU);
    if (memory.write32(base + 0x108U, 0x01095022U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != base + 0x108U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (12U << 2U) ||
        state.read_gpr(10U) != 0x5A5A5A5AU)
        return fail(__LINE__);

    // An overflow in a branch delay slot must report the branch as EPC.
    state.reset();
    state.set_pc(base + 0x110U);
    state.set_next_pc(base + 0x114U);
    state.write_gpr(8U, 0x7FFFFFFFU);
    if (memory.write32(base + 0x110U, 0x10000001U) != MemoryAccess::success ||
        memory.write32(base + 0x114U, 0x21080001U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != base + 0x110U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (12U << 2U) ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
        state.read_gpr(8U) != 0x7FFFFFFFU)
        return fail(__LINE__);

    // Exception in a branch delay slot sets BD and points EPC at the branch.
    state.reset();
    state.set_pc(base + 16U);
    state.set_next_pc(base + 20U);
    if (memory.write32(base + 16U, 0x10000001U) != MemoryAccess::success ||
        memory.write32(base + 20U, 0x0000000CU) != MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot()) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != base + 16U ||
        (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U) return fail(__LINE__);

    // Misaligned instruction fetch records BadVAddr and raises AdEL.
    state.reset();
    state.set_pc(base + 2U);
    state.set_next_pc(base + 6U);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_bad_vaddr) != base + 2U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (4U << 2U)) return fail(__LINE__);

    // MFC0 has a delayed register write; MTC0 and RFE update COP0 state.
    state.reset();
    state.set_pc(base + 24U);
    state.set_next_pc(base + 28U);
    state.write_cop0(cop0_status, 0x3CU);
    if (memory.write32(base + 24U, 0x40086000U) != MemoryAccess::success ||
        memory.write32(base + 28U, 0x00000000U) != MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(8U) != 0U || !state.has_pending_load()) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(8U) != 0x3CU || state.has_pending_load()) return fail(__LINE__);

    state.set_pc(base + 32U);
    state.set_next_pc(base + 36U);
    // PS1-unused Status bits 6-7, 20-21 and 23-27 must read back as zero.
    state.write_gpr(9U, 0x0FB000C0U | 0x00400001U);
    if (memory.write32(base + 32U, 0x40896000U) != MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_cop0(cop0_status) != 0x00400001U) return fail(__LINE__);

    state.set_pc(base + 36U);
    state.set_next_pc(base + 40U);
    state.write_cop0(cop0_status, 0x3CU);
    if (memory.write32(base + 36U, 0x42000010U) != MemoryAccess::success) return fail(__LINE__);
    state.instruction_cache().invalidate(base + 36U);
    if (step_instruction(state, memory) != StepResult::executed ||
        (state.read_cop0(cop0_status) & 0x0FU) != 0x0FU) return fail(__LINE__);

    // PS1 DCIC bits 6-11 and 16-22 are unused and read back as zero.
    // Bits 14-15 are unknown but writable, so preserve them.
    state.set_pc(base + 40U);
    state.set_next_pc(base + 44U);
    // The preceding RFE test leaves the status stack in user mode.
    // Restore kernel mode before testing MTC0 DCIC semantics.
    state.write_cop0(cop0_status, 0U);
    state.write_gpr(9U, 0xFFFFFFFFU);
    if (memory.write32(base + 40U, 0x40893800U) != MemoryAccess::success)
        return fail(__LINE__);
    state.instruction_cache().invalidate(base + 40U);
    const auto dcic_mask_result = step_instruction(state, memory);
    const auto dcic_mask_value = state.read_cop0(cop0_dcic);
    if (dcic_mask_result != StepResult::executed ||
        dcic_mask_value != 0xFF80F03FU) {
        std::cerr << "[MIPS-EXCEPTION-TEST] DCIC mask result="
            << static_cast<unsigned>(dcic_mask_result) << " value=0x"
            << std::hex << dcic_mask_value << std::dec << '\n';
        return fail(__LINE__);
    }
    // The all-ones DCIC fixture also enables breakpoints; clear it so the
    // following user-mode COP0 test reaches the privilege check.
    state.write_cop0(cop0_dcic, 0U);

    // PS1 MTC0 writes to read-only and N/A COP0 registers are ignored.
    state.write_cop0(cop0_tar, 0x11223344U);
    state.write_cop0(cop0_bad_vaddr, 0x22334455U);
    state.write_cop0(cop0_epc, 0x33445566U);
    state.write_cop0(15U, 0x44556677U);
    state.write_gpr(9U, 0xA5A5A5A5U);
    const auto execute_mtc0_ignored_write = [&](std::uint32_t pc,
            std::uint32_t cop0_register) noexcept {
        state.set_pc(pc);
        state.set_next_pc(pc + 4U);
        const auto instruction = 0x40890000U | (cop0_register << 11U);
        if (memory.write32(pc, instruction) != MemoryAccess::success)
            return false;
        state.instruction_cache().invalidate(pc);
        return step_instruction(state, memory) == StepResult::executed;
    };
    if (!execute_mtc0_ignored_write(base + 44U, 6U) ||
        !execute_mtc0_ignored_write(base + 48U, 8U) ||
        !execute_mtc0_ignored_write(base + 52U, 14U) ||
        !execute_mtc0_ignored_write(base + 56U, 15U) ||
        !execute_mtc0_ignored_write(base + 60U, 16U) ||
        state.read_cop0(cop0_tar) != 0x11223344U ||
        state.read_cop0(cop0_bad_vaddr) != 0x22334455U ||
        state.read_cop0(cop0_epc) != 0x33445566U ||
        state.read_cop0(15U) != 0x44556677U)
        return fail(__LINE__);

    // PS1 COP0 registers 16-31 bypass CU0 gating in user mode.
    // Writes are ignored; reads leave rt unchanged and schedule no load.
    constexpr std::uint32_t nonexistent_cop0_code = 0x00010068U;
    state.set_pc(nonexistent_cop0_code);
    state.set_next_pc(nonexistent_cop0_code + 4U);
    state.write_cop0(cop0_status, cop0_status_ku_current);
    state.write_gpr(9U, 0xDEADBEEFU);
    if (memory.write32(nonexistent_cop0_code, 0x40898000U) !=
            MemoryAccess::success)
        return fail(__LINE__);
    state.instruction_cache().invalidate(nonexistent_cop0_code);
    if (step_instruction(state, memory) != StepResult::executed ||
        state.pc() != nonexistent_cop0_code + 4U ||
        state.read_cop0(cop0_status) != cop0_status_ku_current)
        return fail(__LINE__);

    state.set_pc(nonexistent_cop0_code + 8U);
    state.set_next_pc(nonexistent_cop0_code + 12U);
    state.write_gpr(8U, 0xA5A55A5AU);
    if (memory.write32(nonexistent_cop0_code + 8U, 0x40088000U) !=
            MemoryAccess::success)
        return fail(__LINE__);
    state.instruction_cache().invalidate(nonexistent_cop0_code + 8U);
    if (step_instruction(state, memory) != StepResult::executed ||
        state.has_pending_load() ||
        state.read_gpr(8U) != 0xA5A55A5AU)
        return fail(__LINE__);

    // COP0 access from user mode raises Coprocessor Unusable for ordinary
    // registers. Execute from KUSEG so segment privilege does not take precedence.
    constexpr std::uint32_t user_code = 0x00010028U;
    state.set_pc(user_code);
    state.set_next_pc(user_code + 4U);
    state.write_cop0(cop0_status, cop0_status_ku_current);
    if (memory.write32(user_code, 0x40086000U) != MemoryAccess::success) return fail(__LINE__);
    state.instruction_cache().invalidate(user_code);
    const auto user_cop0_result = step_instruction(state, memory);
    if (user_cop0_result != StepResult::exception_taken ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (11U << 2U)) {
        std::cerr << "[MIPS-EXCEPTION-TEST] user COP0 result="
            << static_cast<unsigned>(user_cop0_result)
            << " cause=0x" << std::hex << state.read_cop0(cop0_cause)
            << " status=0x" << state.read_cop0(cop0_status)
            << " pc=0x" << state.pc()
            << " badvaddr=0x" << state.read_cop0(cop0_bad_vaddr)
            << std::dec << "\\n";
        return fail(__LINE__);
    }

    // CU0 explicitly permits COP0 access from user mode on the PlayStation.
    state.set_pc(user_code + 4U);
    state.set_next_pc(user_code + 8U);
    state.write_cop0(cop0_status, cop0_status_ku_current | (1U << 28U));
    if (memory.write32(user_code + 4U, 0x40086000U) != MemoryAccess::success)
        return fail(__LINE__);
    state.instruction_cache().invalidate(user_code + 4U);
    if (step_instruction(state, memory) != StepResult::executed ||
        !state.has_pending_load())
        return fail(__LINE__);

    // CU0 also permits MTC0 and RFE from user mode, not only MFC0.
    state.set_pc(user_code + 8U);
    state.set_next_pc(user_code + 12U);
    state.write_cop0(cop0_status, cop0_status_ku_current | (1U << 28U));
    state.write_gpr(9U, 0x0000000CU);
    if (memory.write32(user_code + 8U, 0x40896000U) != MemoryAccess::success)
        return fail(__LINE__);
    state.instruction_cache().invalidate(user_code + 8U);
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_cop0(cop0_status) != 0x0000000CU)
        return fail(__LINE__);

    constexpr std::uint32_t user_rfe_status =
        cop0_status_ku_current | (1U << 28U) | 0x0CU;
    state.set_pc(user_code + 12U);
    state.set_next_pc(user_code + 16U);
    state.write_cop0(cop0_status, user_rfe_status);
    if (memory.write32(user_code + 12U, 0x42000010U) != MemoryAccess::success)
        return fail(__LINE__);
    state.instruction_cache().invalidate(user_code + 12U);
    constexpr std::uint32_t expected_user_rfe_status =
        (user_rfe_status & ~0x0FU) | ((user_rfe_status >> 2U) & 0x0FU);
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_cop0(cop0_status) != expected_user_rfe_status)
        return fail(__LINE__);

    // Interrupts require global enable and an enabled pending Cause bit.
    state.reset();
    state.set_pc(base + 44U);
    state.set_next_pc(base + 48U);
    state.write_cop0(cop0_status, 0x00000101U); // IEc + IM0
    state.write_cop0(cop0_cause, 0x00000100U);  // software interrupt 0 pending
    state.write_gpr(8U, 0x12345678U);
    if (memory.write32(base + 44U, 0x24090007U) != MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.read_cop0(cop0_epc) != base + 44U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != 0U ||
        state.pc() != normal_vector ||
        state.read_gpr(8U) != 0x12345678U) return fail(__LINE__);

    // A pending interrupt masked by Status must not preempt the instruction.
    state.reset();
    state.set_pc(base + 48U);
    state.set_next_pc(base + 52U);
    state.write_cop0(cop0_status, 0x00000201U); // IEc + IM1, not IM0
    state.write_cop0(cop0_cause, 0x00000100U);  // IM0 pending
    if (memory.write32(base + 48U, 0x24090007U) != MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(9U) != 7U || state.pc() != base + 52U) return fail(__LINE__);

    // A pending interrupt is ignored while the global interrupt enable is clear.
    state.reset();
    state.set_pc(base + 52U);
    state.set_next_pc(base + 56U);
    state.write_cop0(cop0_status, 0x00000100U); // IM0, IEc clear
    state.write_cop0(cop0_cause, 0x00000100U);
    if (memory.write32(base + 52U, 0x240A0009U) != MemoryAccess::success) return fail(__LINE__);
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(10U) != 9U) return fail(__LINE__);


    // A staged delay-slot exception can be applied atomically to CpuState.
    state.reset();
    state.set_pc(base + 64U);
    state.set_next_pc(base + 68U);
    state.set_in_delay_slot(true);
    state.write_cop0(cop0_status, 0x15U);
    state.write_cop0(cop0_cause, 0x0000A500U);
    state.write_cop0(cop0_bad_vaddr, 0xDEADBEEFU);
    state.schedule_load(8U, 0x12345678U);
    // Exercise the staged exception path with every shadow stage occupied.
    // These records are observational only and must be flushed atomically.
    state.cpu_pipeline_state().stage(CpuPipelineStage::fetch).valid = true;
    state.cpu_pipeline_state().stage(CpuPipelineStage::decode).valid = true;
    state.cpu_pipeline_state().stage(CpuPipelineStage::execute).valid = true;
    state.cpu_pipeline_state().stage(CpuPipelineStage::memory).valid = true;
    state.cpu_pipeline_state().stage(CpuPipelineStage::writeback).valid = true;
    auto& staged_history =
        state.cpu_pipeline_state().last_completed_instruction();
    staged_history.valid = true;
    staged_history.successor_pc = base + 68U;
    staged_history.gpr_write_mask = 1U << 8U;
    staged_history.destination_register = 8U;
    staged_history.writeback_pending = true;
    CpuInstructionContinuation continuation{};
    CpuInstructionException staged{};
    if (!capture_cpu_instruction_continuation(
            decode(0x24080001U), base + 64U, base + 68U, true,
            0U, 0U, continuation) ||
        !stage_cpu_instruction_exception(
            5U, false, 0x15U, 0x0000A500U,
            0x3003U, true, continuation) ||
        !take_cpu_instruction_exception(staged, continuation) ||
        !apply_cpu_instruction_exception(staged, state) ||
        state.read_cop0(cop0_epc) != base + 60U ||
        (state.read_cop0(cop0_cause) & 0x80000000U) == 0U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (5U << 2U) ||
        (state.read_cop0(cop0_cause) & 0x0000FF00U) != 0x0000A500U ||
        state.read_cop0(cop0_bad_vaddr) != 0x3003U ||
        state.read_cop0(cop0_status) !=
            ((0x15U & ~0x3FU) | ((0x15U << 2U) & 0x3FU)) ||
        state.pc() != normal_vector || state.next_pc() != normal_vector + 4U ||
        state.in_delay_slot() || state.has_pending_load() ||
        state.cpu_pipeline_state().stage(CpuPipelineStage::fetch).valid ||
        state.cpu_pipeline_state().stage(CpuPipelineStage::decode).valid ||
        state.cpu_pipeline_state().stage(CpuPipelineStage::execute).valid ||
        state.cpu_pipeline_state().stage(CpuPipelineStage::memory).valid ||
        state.cpu_pipeline_state().stage(CpuPipelineStage::writeback).valid ||
        staged_history.valid)
        return fail(__LINE__);

    // Once a load has sampled memory, exception staging must not discard
    // its continuation. The caller must retire the sampled load first; a
    // pending interrupt is handled at the following instruction boundary.
    CpuInstructionContinuation sampled_load_continuation{};
    if (!capture_cpu_instruction_continuation(
            decode(0x8D080000U), base + 72U, base + 76U, false,
            0x3000U, 0x11223344U, sampled_load_continuation) ||
        !suspend_cpu_instruction_continuation(
            sampled_load_continuation, 0x3000U) ||
        !sample_cpu_instruction_continuation(
            0x55667788U, sampled_load_continuation))
        return fail(__LINE__);
    const auto sampled_before = sampled_load_continuation;
    if (stage_cpu_instruction_exception(
            0U, true, 0x00000401U, 0x00000400U,
            0U, false, sampled_load_continuation) ||
        sampled_load_continuation.phase !=
            CpuInstructionContinuationPhase::suspended ||
        !sampled_load_continuation.sample_valid ||
        sampled_load_continuation.sampled_value != 0x55667788U ||
        sampled_load_continuation.exception.valid ||
        sampled_load_continuation.instruction.raw !=
            sampled_before.instruction.raw)
        return fail(__LINE__);

    // Once a memory instruction is suspended, even before its read sample,
    // exception staging cannot replace the in-flight transaction.
    CpuInstructionContinuation unsampled_load_continuation{};
    if (!capture_cpu_instruction_continuation(
            decode(0x8D080000U), base + 68U, base + 72U, false,
            0x3000U, 0x11223344U, unsampled_load_continuation) ||
        !suspend_cpu_instruction_continuation(
            unsampled_load_continuation, 0x3000U))
        return fail(__LINE__);
    const auto unsampled_before = unsampled_load_continuation;
    if (stage_cpu_instruction_exception(
            0U, true, 0x00000401U, 0x00000400U,
            0U, false, unsampled_load_continuation) ||
        unsampled_load_continuation.phase !=
            CpuInstructionContinuationPhase::suspended ||
        unsampled_load_continuation.sample_valid ||
        unsampled_load_continuation.exception.valid ||
        unsampled_load_continuation.instruction.raw !=
            unsampled_before.instruction.raw ||
        unsampled_load_continuation.effective_address != 0x3000U)
        return fail(__LINE__);

    // The in-flight guard applies to every load encoding, including
    // byte/halfword loads and the unaligned merge operations.
    constexpr std::array<std::uint32_t, 7U> load_opcodes{
        0x80080001U, // LB
        0x90080002U, // LBU
        0x84080002U, // LH
        0x94080000U, // LHU
        0x8C080000U, // LW
        0x88080001U, // LWL
        0x98080002U  // LWR
    };
    for (const auto raw : load_opcodes) {
        const auto immediate = static_cast<std::int32_t>(
            static_cast<std::int16_t>(raw & 0xFFFFU));
        const auto effective_address =
            0x3000U + static_cast<std::uint32_t>(immediate);

        // A captured load may still stage a synchronous data-bus exception
        // before its transaction is suspended or sampled.
        CpuInstructionContinuation captured_load{};
        if (!capture_cpu_instruction_continuation(
                decode(raw), base + 76U, base + 80U, false,
                0x3000U, 0x11223344U, captured_load) ||
            !stage_cpu_instruction_exception(
                7U, false, 0U, 0U, 0U, false, captured_load) ||
            captured_load.phase !=
                CpuInstructionContinuationPhase::exception_pending ||
            !captured_load.exception.valid ||
            captured_load.exception.code != 7U ||
            captured_load.exception.bad_vaddr_valid)
            return fail(__LINE__);

        // Once suspended, the same load must reject exception replacement.
        CpuInstructionContinuation load{};
        if (!capture_cpu_instruction_continuation(
                decode(raw), base + 76U, base + 80U, false,
                0x3000U, 0x11223344U, load) ||
            !suspend_cpu_instruction_continuation(
                load, effective_address) ||
            stage_cpu_instruction_exception(
                0U, true, 0x00000401U, 0x00000400U,
                0U, false, load) ||
            load.phase != CpuInstructionContinuationPhase::suspended ||
            load.exception.valid ||
            load.effective_address != effective_address)
            return fail(__LINE__);
    }

    // A transformed/ready load is equally non-cancellable by exception
    // staging: its result remains available for one-shot architectural commit.
    if (!prepare_cpu_instruction_resume(
            0xFFFFFF88U, sampled_load_continuation) ||
        stage_cpu_instruction_exception(
            7U, false, 0U, 0U, 0U, false, sampled_load_continuation) ||
        sampled_load_continuation.phase !=
            CpuInstructionContinuationPhase::ready_to_resume ||
        !sampled_load_continuation.result_valid ||
        sampled_load_continuation.result_value != 0xFFFFFF88U)
        return fail(__LINE__);

    // Invalid staged outcomes are rejected without partially changing state.
    state.reset();
    state.set_pc(base + 80U);
    state.set_next_pc(base + 84U);
    state.write_cop0(cop0_status, 0x15U);
    CpuInstructionException invalid_staged{};
    invalid_staged.valid = true;
    invalid_staged.code = 10U;
    invalid_staged.cause = 10U << 2U;
    invalid_staged.status = 0x15U;
    invalid_staged.vector_pc = normal_vector + 4U; // Deliberately invalid.
    invalid_staged.vector_next_pc = normal_vector + 8U;
    if (apply_cpu_instruction_exception(invalid_staged, state) ||
        state.pc() != base + 80U || state.next_pc() != base + 84U ||
        state.read_cop0(cop0_status) != 0x15U)
        return fail(__LINE__);


    CpuInstructionException invalid_interrupt{};
    invalid_interrupt.valid = true;
    invalid_interrupt.interrupt = true;
    invalid_interrupt.code = 0U;
    invalid_interrupt.cause = 0x00000100U;
    invalid_interrupt.status = 0x00000004U; // IEp set, but IM0 is masked.
    invalid_interrupt.vector_pc = normal_vector;
    invalid_interrupt.vector_next_pc = normal_vector + 4U;
    state.reset();
    state.set_pc(base + 84U);
    state.set_next_pc(base + 88U);
    if (apply_cpu_instruction_exception(invalid_interrupt, state) ||
        state.pc() != base + 84U || state.next_pc() != base + 88U)
        return fail(__LINE__);

    // A pre-sample data-bus fault can retire with its paired CPU load state.
    state.reset();
    state.set_pc(base + 88U);
    state.set_next_pc(base + 92U);
    state.write_cop0(cop0_status, 0x15U);
    state.write_cop0(cop0_bad_vaddr, 0xDEADBEEFU);
    CpuMemoryLoadRequest memory_request{};
    memory_request.instruction_pc = base + 88U;
    memory_request.instruction_word = 0x8D080000U;
    memory_request.virtual_address = 0x3000U;
    memory_request.destination_value_before = 0x11223344U;
    memory_request.destination_register = 8U;
    memory_request.transfer_bytes = 4U;
    memory_request.next_pc = base + 92U;
    CpuMemoryLoadState memory_load{};
    CpuLoadTransactionRequest bus_request{};
    bus_request.virtual_address = 0x3000U;
    bus_request.physical_address = 0x3000U;
    bus_request.destination_value_before = 0x11223344U;
    bus_request.destination_register = 8U;
    bus_request.transfer_width = ExternalBusTransferWidth::bits32;
    CpuLoadTransactionState bus_load{};
    if (!begin_cpu_memory_load(memory_request, memory_load) ||
        !begin_cpu_load_transaction(bus_request, bus_load) ||
        !fault_cpu_memory_load_pipeline(
            CpuMemoryFault::bus_error, memory_load, bus_load))
        return fail(__LINE__);

    CpuInstructionContinuation bus_fault_continuation{};
    CpuInstructionException bus_fault_exception{};
    if (!capture_cpu_instruction_continuation(
            decode(0x8D080000U), base + 88U, base + 92U, false,
            0x3000U, 0x11223344U, bus_fault_continuation) ||
        !stage_cpu_instruction_exception(
            7U, false, 0x15U, 0U, 0U, false, bus_fault_continuation) ||
        !take_cpu_instruction_exception(
            bus_fault_exception, bus_fault_continuation) ||
        !apply_cpu_instruction_exception(
            bus_fault_exception, state, memory_load, bus_load) ||
        memory_load.phase != CpuMemoryOperationPhase::idle ||
        bus_load.phase != CpuLoadTransactionPhase::idle ||
        state.pc() != normal_vector ||
        state.read_cop0(cop0_bad_vaddr) != 0xDEADBEEFU)
        return fail(__LINE__);

    // An exception cannot discard an issued request that may still own the
    // external bus. The caller must first resolve/fault the bus transaction.
    state.reset();
    state.set_pc(base + 96U);
    state.set_next_pc(base + 100U);
    if (!begin_cpu_memory_load(memory_request, memory_load) ||
        !begin_cpu_load_transaction(bus_request, bus_load))
        return fail(__LINE__);
    CpuInstructionContinuation in_flight_continuation{};
    CpuInstructionException in_flight_exception{};
    if (!capture_cpu_instruction_continuation(
            decode(0x8D080000U), base + 96U, base + 100U, false,
            0x3000U, 0x11223344U, in_flight_continuation) ||
        !stage_cpu_instruction_exception(
            10U, false, 0U, 0U, 0U, false, in_flight_continuation) ||
        !take_cpu_instruction_exception(
            in_flight_exception, in_flight_continuation) ||
        apply_cpu_instruction_exception(
            in_flight_exception, state, memory_load, bus_load) ||
        memory_load.phase != CpuMemoryOperationPhase::issued ||
        bus_load.phase != CpuLoadTransactionPhase::issued ||
        state.pc() != base + 96U)
        return fail(__LINE__);
    if (!fault_cpu_memory_load_pipeline(
            CpuMemoryFault::bus_error, memory_load, bus_load))
        return fail(__LINE__);


    // Even a pre-sample CPU fault cannot enter the architectural exception
    // while the external waveform still owns the arbiter.
    CpuInstructionContinuation session_continuation{};
    CpuInstructionException session_exception{};
    ExternalBusArbiterState active_arbiter{};
    active_arbiter.owner = ExternalBusOwner::cpu;
    ExternalBusTransactionSession active_session{};
    active_session.owner = ExternalBusOwner::cpu;
    active_session.active = true;
    active_session.waveform.phase = ExternalBusWaveformPhase::active_strobe;
    state.reset();
    state.set_pc(base + 104U);
    state.set_next_pc(base + 108U);
    if (!capture_cpu_instruction_continuation(
            decode(0x8D080000U), base + 104U, base + 108U, false,
            0x3000U, 0x11223344U, session_continuation) ||
        !stage_cpu_instruction_exception(
            7U, false, 0U, 0U, 0U, false, session_continuation) ||
        !take_cpu_instruction_exception(
            session_exception, session_continuation) ||
        apply_cpu_instruction_exception(
            session_exception, state, memory_load, bus_load,
            active_arbiter, active_session) ||
        state.pc() != base + 104U ||
        active_arbiter.owner != ExternalBusOwner::cpu ||
        !active_session.active)
        return fail(__LINE__);


    // A matching DMA-owned session is independent: CPU exception entry must
    // leave the DMA owner, waveform and queued DMA requests untouched.
    CpuInstructionContinuation dma_exception_continuation{};
    CpuInstructionException dma_exception{};
    ExternalBusArbiterState dma_arbiter{};
    dma_arbiter.owner = ExternalBusOwner::dma;
    dma_arbiter.dma_channel = 2U;
    dma_arbiter.requests.dma_pending[4U] = true;
    dma_arbiter.requests.dma_priority[4U] = 1U;
    ExternalBusTransactionSession dma_session{};
    dma_session.owner = ExternalBusOwner::dma;
    dma_session.dma_channel = 2U;
    dma_session.active = true;
    dma_session.waveform.phase = ExternalBusWaveformPhase::active_strobe;
    dma_session.waveform.remaining_phase_cycles = 3U;
    state.reset();
    if (!state.write_queue().enqueue(0x00001000U, 0xDEADBEEFU, 0x0FU))
        return fail(__LINE__);
    state.set_pc(base + 112U);
    state.set_next_pc(base + 116U);
    if (!capture_cpu_instruction_continuation(
            decode(0x0000000CU), base + 112U, base + 116U, false,
            0U, 0U, dma_exception_continuation) ||
        !stage_cpu_instruction_exception(
            8U, false, 0U, 0U, 0U, false, dma_exception_continuation) ||
        !take_cpu_instruction_exception(
            dma_exception, dma_exception_continuation))
        return fail(__LINE__);

    auto mismatched_dma_arbiter = dma_arbiter;
    mismatched_dma_arbiter.dma_channel = 3U;
    if (apply_cpu_instruction_exception(
            dma_exception, state, memory_load, bus_load,
            mismatched_dma_arbiter, dma_session) ||
        state.pc() != base + 112U ||
        mismatched_dma_arbiter.owner != ExternalBusOwner::dma ||
        !dma_session.active)
        return fail(__LINE__);

    if (!apply_cpu_instruction_exception(
            dma_exception, state, memory_load, bus_load,
            dma_arbiter, dma_session) ||
        state.pc() != normal_vector ||
        state.write_queue().size() != 1U ||
        state.write_queue().front() == nullptr ||
        state.write_queue().front()->address != 0x00001000U ||
        state.write_queue().front()->value != 0xDEADBEEFU ||
        dma_arbiter.owner != ExternalBusOwner::dma ||
        dma_arbiter.dma_channel != 2U ||
        !dma_arbiter.requests.dma_pending[4U] ||
        !dma_session.active ||
        dma_session.waveform.phase != ExternalBusWaveformPhase::active_strobe ||
        dma_session.waveform.remaining_phase_cycles != 3U)
        return fail(__LINE__);


    // A completed DMA waveform has released the arbiter and is a safe
    // boundary for CPU exception entry, regardless of which master owned it.
    CpuInstructionContinuation completed_dma_continuation{};
    CpuInstructionException completed_dma_exception{};
    dma_arbiter.owner = ExternalBusOwner::none;
    dma_arbiter.dma_channel = 0xFFU;
    dma_session.active = false;
    dma_session.waveform.phase = ExternalBusWaveformPhase::complete;
    state.reset();
    state.set_pc(base + 120U);
    state.set_next_pc(base + 124U);
    auto stale_completed_dma_arbiter = dma_arbiter;
    stale_completed_dma_arbiter.dma_channel = 2U;
    if (!capture_cpu_instruction_continuation(
            decode(0x0000000CU), base + 120U, base + 124U, false,
            0U, 0U, completed_dma_continuation) ||
        !stage_cpu_instruction_exception(
            8U, false, 0U, 0U, 0U, false, completed_dma_continuation) ||
        !take_cpu_instruction_exception(
            completed_dma_exception, completed_dma_continuation))
        return fail(__LINE__);

    if (apply_cpu_instruction_exception(
            completed_dma_exception, state, memory_load, bus_load,
            stale_completed_dma_arbiter, dma_session) ||
        state.pc() != base + 120U ||
        stale_completed_dma_arbiter.owner != ExternalBusOwner::none)
        return fail(__LINE__);

    if (!apply_cpu_instruction_exception(
            completed_dma_exception, state, memory_load, bus_load,
            dma_arbiter, dma_session) ||
        state.pc() != normal_vector ||
        dma_arbiter.owner != ExternalBusOwner::none ||
        dma_session.active ||
        dma_session.owner != ExternalBusOwner::dma ||
        dma_session.waveform.phase != ExternalBusWaveformPhase::complete)
        return fail(__LINE__);


    // A CPU load result may be sampled only inside the matching active read
    // strobe, not during setup or against a stale plan.
    ExternalBusTransactionRequest sample_request{};
    sample_request.master = ExternalBusMaster::cpu;
    sample_request.intent = ExternalBusIntent::data_read;
    sample_request.direction = ExternalBusDirection::read;
    sample_request.region = ExternalBusRegion::expansion_1;
    sample_request.virtual_address = 0x1F000100U;
    sample_request.physical_address = 0x1F000100U;
    sample_request.transfer_width = ExternalBusTransferWidth::bits16;
    ExternalBusTimingProfile sample_profile{};
    sample_profile.device_width = ExternalDeviceBusWidth::bits16;
    ExternalBusTransactionPlan sample_plan{};
    ExternalBusStrobeTiming sample_timing{};
    sample_timing.direction = ExternalBusDirection::read;
    sample_timing.chip_select_setup_cycles = 1U;
    sample_timing.pre_strobe_delay_cycles = 1U;
    sample_timing.strobe_active_cycles = 2U;
    ExternalBusArbiterState sample_arbiter{};
    sample_arbiter.owner = ExternalBusOwner::cpu;
    CpuMemoryLoadRequest sample_memory_request{};
    sample_memory_request.virtual_address = sample_request.virtual_address;
    sample_memory_request.destination_register = 9U;
    sample_memory_request.transfer_bytes = 2U;
    sample_memory_request.destination_value_before = 0x11223344U;
    CpuMemoryLoadState sample_memory{};
    CpuLoadTransactionState sample_load{};
    ExternalBusTransactionSession sample_session{};
    if (!make_external_bus_transaction_plan(
            sample_request, sample_profile, sample_plan) ||
        !begin_cpu_memory_load_pipeline(
            sample_memory_request, sample_plan, sample_memory, sample_load) ||
        !begin_cpu_load_transaction_session(
            sample_arbiter, sample_plan, sample_timing,
            sample_load, sample_session) ||
        !mark_cpu_memory_load_pipeline_pending(sample_memory, sample_load) ||
        sample_cpu_memory_load_pipeline_at_active_strobe(
            0xA55AU, sample_arbiter, sample_plan, sample_timing,
            sample_session, sample_memory, sample_load) ||
        sample_load.sample_valid)
        return fail(__LINE__);

    for (unsigned cycle = 0U;
         cycle < 4U &&
             sample_session.waveform.phase !=
                 ExternalBusWaveformPhase::active_strobe;
         ++cycle) {
        if (!advance_cpu_load_transaction_session_one_cycle(
                sample_arbiter, sample_plan, sample_timing,
                sample_load, sample_session))
            return fail(__LINE__);
    }
    auto stale_sample_plan = sample_plan;
    stale_sample_plan.request.virtual_address += 2U;
    CpuLoadReadProbe read_probe{0xA55AU, 0U, false};
    if (sample_session.waveform.phase !=
            ExternalBusWaveformPhase::active_strobe ||
        read_cpu_memory_load_pipeline_at_active_strobe(
            &read_probe, read_cpu_load_probe, sample_arbiter, stale_sample_plan,
            sample_timing, sample_session, sample_memory, sample_load) ||
        read_probe.calls != 0U || sample_load.sample_valid ||
        read_cpu_memory_load_pipeline_at_active_strobe(
            &read_probe, read_cpu_load_probe, sample_arbiter, sample_plan,
            sample_timing, sample_session, sample_memory, sample_load) ||
        read_probe.calls != 1U || sample_load.sample_valid)
        return fail(__LINE__);
    read_probe.succeeds = true;
    if (!read_cpu_memory_load_pipeline_at_active_strobe(
            &read_probe, read_cpu_load_probe, sample_arbiter, sample_plan,
            sample_timing, sample_session, sample_memory, sample_load) ||
        read_probe.calls != 2U || !sample_load.sample_valid ||
        sample_load.sampled_value != 0xA55AU ||
        read_cpu_memory_load_pipeline_at_active_strobe(
            &read_probe, read_cpu_load_probe, sample_arbiter, sample_plan,
            sample_timing, sample_session, sample_memory, sample_load) ||
        read_probe.calls != 2U || sample_load.sampled_value != 0xA55AU)
        return fail(__LINE__);

    // An already-sampled MMIO read is not an exception-safe cancellation
    // point while its architectural continuation is still pending.
    state.reset();
    state.set_pc(base + 160U);
    state.set_next_pc(base + 164U);
    const auto sampled_pc = state.pc();
    if (apply_cpu_instruction_exception(
            completed_dma_exception, state, sample_memory, sample_load) ||
        state.pc() != sampled_pc ||
        sample_memory.phase != CpuMemoryOperationPhase::pending ||
        sample_load.phase != CpuLoadTransactionPhase::sampled ||
        !sample_load.sample_valid || sample_load.sampled_value != 0xA55AU)
        return fail(__LINE__);

    // Finish the already-sampled operation without another reader call,
    // release its waveform, then exception entry may clean the completed pair.
    for (unsigned cycle = 0U; sample_session.active && cycle < 8U; ++cycle) {
        if (!advance_external_bus_transaction_session_one_cycle(
                sample_arbiter, sample_plan, sample_timing, sample_session))
            return fail(__LINE__);
    }
    if (sample_session.active ||
        sample_session.waveform.phase != ExternalBusWaveformPhase::complete ||
        sample_arbiter.owner != ExternalBusOwner::none ||
        !complete_cpu_load_transaction(sample_load) ||
        !complete_cpu_memory_load_pipeline(
            0x0000A55AU, sample_memory, sample_load) ||
        !apply_cpu_instruction_exception(
            completed_dma_exception, state, sample_memory, sample_load,
            sample_arbiter, sample_session) ||
        state.pc() != normal_vector ||
        sample_memory.phase != CpuMemoryOperationPhase::idle ||
        sample_load.phase != CpuLoadTransactionPhase::idle ||
        read_probe.calls != 2U)
        return fail(__LINE__);


    // COP0 debug exceptions use a distinct vector even though ExcCode is 9.
    // The ordinary BREAK instruction must continue to use the general vector.
    state.reset();
    state.set_pc(base + 0x1C0U);
    state.set_next_pc(base + 0x1C4U);
    state.write_cop0(cop0_status, cop0_status_bev);
    if (memory.write32(base + 0x1C0U, 0x0000000DU) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.pc() != bev_vector ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (9U << 2U))
        return fail(__LINE__);

    constexpr std::array<std::uint32_t, 2U> debug_statuses{
        0x00000015U, cop0_status_bev | 0x00000015U};
    constexpr std::array<std::uint32_t, 2U> debug_vectors{
        0x80000040U, 0xBFC00140U};
    for (std::size_t i = 0U; i < debug_statuses.size(); ++i) {
        CpuInstructionContinuation debug_continuation{};
        CpuInstructionException debug_exception{};
        const auto old_status = debug_statuses[i];
        constexpr std::uint32_t old_cause = 0x0000A500U;
        state.reset();
        state.set_pc(base + 0x200U);
        state.set_next_pc(base + 0x204U);
        state.set_in_delay_slot(true);
        if (!capture_cpu_instruction_continuation(
                decode(0x24080001U), base + 0x200U, base + 0x204U,
                true, 0U, 0U, debug_continuation) ||
            !stage_cpu_instruction_exception(
                9U, false, old_status, old_cause, 0U, false,
                debug_continuation, CpuInstructionExceptionClass::debug) ||
            !take_cpu_instruction_exception(
                debug_exception, debug_continuation) ||
            debug_exception.exception_class !=
                CpuInstructionExceptionClass::debug ||
            !apply_cpu_instruction_exception(debug_exception, state) ||
            state.read_cop0(cop0_epc) != base + 0x1FCU ||
            state.read_cop0(cop0_cause) !=
                (old_cause | (9U << 2U) | cop0_cause_branch_delay) ||
            state.read_cop0(cop0_status) !=
                ((old_status & ~0x3FU) | ((old_status << 2U) & 0x3FU)) ||
            state.pc() != debug_vectors[i] ||
            state.next_pc() != debug_vectors[i] + 4U ||
            state.in_delay_slot())
            return fail(__LINE__);
    }

    // A malformed debug-class record is rejected atomically; debug class
    // cannot be used to disguise a different ExcCode or an ordinary BREAK.
    CpuInstructionException invalid_debug{};
    invalid_debug.valid = true;
    invalid_debug.exception_class = CpuInstructionExceptionClass::debug;
    invalid_debug.code = 8U;
    invalid_debug.cause = 8U << 2U;
    invalid_debug.status = 0U;
    invalid_debug.vector_pc = 0x80000040U;
    invalid_debug.vector_next_pc = 0x80000044U;
    state.reset();
    state.set_pc(base + 0x220U);
    state.set_next_pc(base + 0x224U);
    state.write_cop0(cop0_status, 0x15U);
    state.write_cop0(cop0_cause, 0x00005500U);
    if (apply_cpu_instruction_exception(invalid_debug, state) ||
        state.pc() != base + 0x220U ||
        state.next_pc() != base + 0x224U ||
        state.read_cop0(cop0_status) != 0x15U ||
        state.read_cop0(cop0_cause) != 0x00005500U)
        return fail(__LINE__);

    // A staged general BREAK exception remains on the general vector.
    CpuInstructionContinuation general_break_continuation{};
    CpuInstructionException general_break_exception{};
    if (!capture_cpu_instruction_continuation(
            decode(0x0000000DU), base + 0x224U, base + 0x228U,
            false, 0U, 0U, general_break_continuation) ||
        !stage_cpu_instruction_exception(
            9U, false, cop0_status_bev, 0U, 0U, false,
            general_break_continuation) ||
        !take_cpu_instruction_exception(
            general_break_exception, general_break_continuation) ||
        general_break_exception.exception_class !=
            CpuInstructionExceptionClass::general ||
        !apply_cpu_instruction_exception(general_break_exception, state) ||
        state.pc() != bev_vector)
        return fail(__LINE__);

    // DCIC bits 12-13 discard ordinary CPU stores without an exception.
    // Cover byte/half/word and both merge-store forms; each instruction still
    // retires normally while RAM remains unchanged.
    constexpr std::uint32_t discard_store_pc = base + 0x280U;
    constexpr std::uint32_t discard_store_address = base + 0x300U;
    constexpr std::uint32_t discard_store_value = 0xA1B2C3D4U;
    constexpr std::uint32_t original_store_value = 0x55667788U;
    constexpr std::array<std::uint32_t, 5U> discarded_store_opcodes{
        0xA0220000U, // SB r2,0(r1)
        0xA4220000U, // SH r2,0(r1)
        0xAC220000U, // SW r2,0(r1)
        0xA8220000U, // SWL r2,0(r1)
        0xB8220000U  // SWR r2,0(r1)
    };
    constexpr std::array<std::uint32_t, 5U> discarded_store_addresses{
        discard_store_address, discard_store_address,
        discard_store_address, discard_store_address + 1U,
        discard_store_address + 2U
    };
    constexpr std::array<std::uint32_t, 2U> discard_controls{
        1U << 12U, 1U << 13U
    };
    for (std::size_t i = 0U; i < discarded_store_opcodes.size(); ++i) {
        for (const auto discard_bits : discard_controls) {
            state.reset();
            state.set_pc(discard_store_pc);
            state.set_next_pc(discard_store_pc + 4U);
            state.write_gpr(1U, discarded_store_addresses[i]);
            state.write_gpr(2U, discard_store_value);
            state.write_cop0(cop0_dcic, discard_bits);
            if (memory.write32(discard_store_address, original_store_value) !=
                    MemoryAccess::success ||
                memory.write32(discard_store_pc, discarded_store_opcodes[i]) !=
                    MemoryAccess::success ||
                step_instruction(state, memory) != StepResult::executed ||
                state.pc() != discard_store_pc + 4U ||
                memory.read32(discard_store_address, word_value) !=
                    MemoryAccess::success ||
                word_value != original_store_value)
                return fail(__LINE__);
        }
    }

    // With both discard bits clear, a normal SW still reaches memory.
    state.reset();
    state.set_pc(discard_store_pc);
    state.set_next_pc(discard_store_pc + 4U);
    state.write_gpr(1U, discard_store_address);
    state.write_gpr(2U, discard_store_value);
    state.write_cop0(cop0_dcic, 0U);
    if (memory.write32(discard_store_address, original_store_value) !=
            MemoryAccess::success ||
        memory.write32(discard_store_pc, 0xAC220000U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        memory.read32(discard_store_address, word_value) != MemoryAccess::success ||
        word_value != discard_store_value)
        return fail(__LINE__);

    // COP0 trace mode reports conditional branches whether taken or not.
    constexpr std::uint32_t trace_pc = base + 0x340U;
    constexpr std::uint32_t trace_flags = cop0_dcic_db | cop0_dcic_trace;
    state.reset();
    state.set_pc(trace_pc);
    state.set_next_pc(trace_pc + 4U);
    state.write_gpr(1U, 7U);
    state.write_gpr(2U, 7U);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_te | cop0_dcic_kd | cop0_dcic_tr);
    if (memory.write32(trace_pc, 0x10220001U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.pc() != 0x80000040U ||
        state.read_cop0(cop0_epc) != trace_pc ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (9U << 2U) ||
        (state.read_cop0(cop0_dcic) & trace_flags) != trace_flags)
        return fail(__LINE__);

    // With TR clear, a not-taken branch still records a trace event and runs.
    state.reset();
    state.set_pc(trace_pc);
    state.set_next_pc(trace_pc + 4U);
    state.write_gpr(1U, 7U);
    state.write_gpr(2U, 9U);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_te | cop0_dcic_kd);
    if (memory.write32(trace_pc, 0x10220001U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        !state.in_delay_slot() ||
        (state.read_cop0(cop0_dcic) & trace_flags) != trace_flags)
        return fail(__LINE__);

    // Trace segment gating follows the fetched instruction's address.
    state.reset();
    state.set_pc(trace_pc);
    state.set_next_pc(trace_pc + 4U);
    state.write_cop0(cop0_dcic,
        cop0_dcic_de | cop0_dcic_te | cop0_dcic_ud | cop0_dcic_tr);
    if (memory.write32(trace_pc, 0x10220001U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        (state.read_cop0(cop0_dcic) & trace_flags) != 0U)
        return fail(__LINE__);

    // Trace trapping also covers absolute jumps and register-indirect jumps.
    // JAL/JALR must not publish their link register when the trace trap wins.
    constexpr std::array<std::uint32_t, 4> traced_jump_opcodes{
        0x08000004U, // J
        0x0C000004U, // JAL
        0x00200008U, // JR r1
        0x0020F809U  // JALR r31, r1
    };
    for (const auto opcode : traced_jump_opcodes) {
        state.reset();
        state.set_pc(trace_pc);
        state.set_next_pc(trace_pc + 4U);
        state.write_gpr(1U, 0x80018000U);
        state.write_gpr(31U, 0x13579BDFU);
        state.write_cop0(cop0_dcic,
            cop0_dcic_de | cop0_dcic_te | cop0_dcic_kd | cop0_dcic_tr);
        if (memory.write32(trace_pc, opcode) != MemoryAccess::success ||
            step_instruction(state, memory) != StepResult::exception_taken ||
            state.pc() != 0x80000040U ||
            state.read_cop0(cop0_epc) != trace_pc ||
            state.read_gpr(31U) != 0x13579BDFU ||
            (state.read_cop0(cop0_dcic) & trace_flags) != trace_flags)
            return fail(__LINE__);
    }

    // COP0 trace treats BC0F and BC0T as control transfers before execution.
    // The trap path must not schedule either branch; the status-only path
    // records T and then preserves the PS1 always-false condition behavior.
    constexpr std::uint32_t trace_cop0_branch_pc = base + 0x5C0U;
    constexpr std::array<std::uint32_t, 2U> traced_cop0_branches{
        0x41000003U, // BC0F: always taken
        0x41010003U  // BC0T: never taken
    };
    for (std::size_t i = 0U; i < traced_cop0_branches.size(); ++i) {
        const bool should_take = (i == 0U);
        state.reset();
        state.set_pc(trace_cop0_branch_pc);
        state.set_next_pc(trace_cop0_branch_pc + 4U);
        state.write_cop0(cop0_status, 1U << 28U); // CU0 enabled.
        state.write_cop0(cop0_tar, 0xCAFEBABEU);
        state.write_cop0(cop0_dcic,
            cop0_dcic_de | cop0_dcic_te | cop0_dcic_kd | cop0_dcic_tr);
        if (memory.write32(trace_cop0_branch_pc, traced_cop0_branches[i]) !=
                MemoryAccess::success ||
            step_instruction(state, memory) != StepResult::exception_taken ||
            state.pc() != 0x80000040U ||
            state.read_cop0(cop0_epc) != trace_cop0_branch_pc ||
            (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) != 0U ||
            state.read_cop0(cop0_tar) != 0xCAFEBABEU ||
            (state.read_cop0(cop0_dcic) & trace_flags) != trace_flags)
            return fail(__LINE__);

        state.reset();
        state.set_pc(trace_cop0_branch_pc);
        state.set_next_pc(trace_cop0_branch_pc + 4U);
        state.write_cop0(cop0_status, 1U << 28U); // CU0 enabled.
        state.write_cop0(cop0_dcic,
            cop0_dcic_de | cop0_dcic_te | cop0_dcic_kd);
        if (memory.write32(trace_cop0_branch_pc, traced_cop0_branches[i]) !=
                MemoryAccess::success ||
            memory.write32(trace_cop0_branch_pc + 4U, 0x24080066U) !=
                MemoryAccess::success ||
            step_instruction(state, memory) != StepResult::executed ||
            !state.in_delay_slot() ||
            state.next_pc() != (should_take
                ? trace_cop0_branch_pc + 16U : trace_cop0_branch_pc + 8U) ||
            (state.read_cop0(cop0_dcic) & trace_flags) != trace_flags)
            return fail(__LINE__);
    }


    // BC0F/BC0T require CU0 even in kernel mode. A disabled COP0
    // raises Coprocessor Unusable (CE=0) before scheduling a branch.
    constexpr std::uint32_t cop0_branch_pc = base + 0x3C0U;
    constexpr std::uint32_t cop0_branch_target = cop0_branch_pc + 16U;
    constexpr std::array<std::uint32_t, 2U> disabled_cop0_branch_opcodes{
        0x41000003U, 0x41010003U
    };
    for (const auto opcode : disabled_cop0_branch_opcodes) {
        state.reset();
        state.set_pc(cop0_branch_pc);
        state.set_next_pc(cop0_branch_pc + 4U);
        state.write_cop0(cop0_status, 0U); // Kernel, CU0 disabled.
        if (memory.write32(cop0_branch_pc, opcode) != MemoryAccess::success ||
            step_instruction(state, memory) != StepResult::exception_taken ||
            state.pc() != normal_vector ||
            state.read_cop0(cop0_epc) != cop0_branch_pc ||
            (state.read_cop0(cop0_cause) & 0x7CU) != (11U << 2U) ||
            (state.read_cop0(cop0_cause) & (3U << 28U)) != 0U ||
            state.in_delay_slot())
            return fail(__LINE__);
    }

    // The same CU0 gate applies in user mode.
    constexpr std::uint32_t user_cop0_branch_pc = 0x000103C0U;
    state.reset();
    state.set_pc(user_cop0_branch_pc);
    state.set_next_pc(user_cop0_branch_pc + 4U);
    state.write_cop0(cop0_status, cop0_status_ku_current);
    if (memory.write32(user_cop0_branch_pc, 0x41000003U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (11U << 2U) ||
        state.read_cop0(cop0_epc) != user_cop0_branch_pc)
        return fail(__LINE__);

    // With CU0 enabled, the PS1 condition input is always false:
    // BC0F always branches, BC0T never branches, and both execute a delay slot.
    constexpr std::array<std::uint32_t, 4U> cop0_branch_opcodes{
        0x41000003U, // BC0F
        0x41010003U, // BC0T
        0x41020003U, // BC0F, ignored RT bit 1
        0x41030003U  // BC0T, ignored RT bit 1
    };
    for (std::size_t i = 0U; i < cop0_branch_opcodes.size(); ++i) {
        const bool should_take = (i == 0U || i == 2U);
        state.reset();
        state.set_pc(cop0_branch_pc);
        state.set_next_pc(cop0_branch_pc + 4U);
        state.write_cop0(cop0_status, 1U << 28U); // Kernel, CU0 enabled.
        if (memory.write32(cop0_branch_pc, cop0_branch_opcodes[i]) !=
                MemoryAccess::success ||
            memory.write32(cop0_branch_pc + 4U, 0x24080055U) !=
                MemoryAccess::success ||
            step_instruction(state, memory) != StepResult::executed ||
            !state.in_delay_slot() ||
            state.pc() != cop0_branch_pc + 4U ||
            state.next_pc() != (should_take ? cop0_branch_target : cop0_branch_pc + 8U))
            return fail(__LINE__);

        if (step_instruction(state, memory) != StepResult::executed ||
            state.in_delay_slot() ||
            state.read_gpr(8U) != 0x55U ||
            state.pc() != (should_take ? cop0_branch_target : cop0_branch_pc + 8U))
            return fail(__LINE__);
    }


    // BC0F's resolved taken target and BC0T's resolved fall-through must
    // both seed the data-break PC look-ahead window after their delay slot.
    constexpr std::uint32_t cop0_lookahead_pc = base + 0x520U;
    constexpr std::uint32_t cop0_lookahead_target = cop0_lookahead_pc + 16U;
    for (const bool take_branch : std::array<bool, 2U>{true, false}) {
        state.reset();
        state.set_pc(cop0_lookahead_pc);
        state.set_next_pc(cop0_lookahead_pc + 4U);
        state.write_cop0(cop0_status, 1U << 28U); // Kernel, CU0 enabled.
        state.write_gpr(1U, watched_address);
        state.write_cop0(cop0_bpc, take_branch
            ? cop0_lookahead_target + 8U
            : cop0_lookahead_pc + 16U);
        state.write_cop0(cop0_bpcm, 0xFFFFFFFFU);
        state.write_cop0(cop0_bda, watched_address);
        state.write_cop0(cop0_bdam, 0xFFFFFFFFU);
        state.write_cop0(cop0_tar, 0xCAFEBABEU);
        state.write_cop0(cop0_dcic,
            cop0_dcic_de | cop0_dcic_pce | cop0_dcic_dae |
            cop0_dcic_dr | cop0_dcic_kd | cop0_dcic_tr);
        if (memory.write32(cop0_lookahead_pc,
                take_branch ? 0x41000003U : 0x41010003U) !=
                MemoryAccess::success ||
            memory.write32(cop0_lookahead_pc + 4U, 0x8C280000U) !=
                MemoryAccess::success ||
            step_instruction(state, memory) != StepResult::executed ||
            !state.in_delay_slot() ||
            state.next_pc() != (take_branch
                ? cop0_lookahead_target : cop0_lookahead_pc + 8U) ||
            step_instruction(state, memory) != StepResult::exception_taken ||
            state.read_cop0(cop0_epc) != cop0_lookahead_pc ||
            (state.read_cop0(cop0_cause) & cop0_cause_branch_delay) == 0U ||
            ((state.read_cop0(cop0_cause) & cop0_cause_branch_taken) != 0U) !=
                take_branch ||
            state.read_cop0(cop0_tar) != (take_branch
                ? cop0_lookahead_target : 0xCAFEBABEU) ||
            (state.read_cop0(cop0_dcic) & cop0_dcic_pc) == 0U)
            return fail(__LINE__);
    }


    // PS1 LWC0/SWC0 are unsupported coprocessor memory transfers and
    // always raise CpU (CE=0), independent of privilege mode and CU0.
    // They must not calculate/use the effective address or touch memory.
    constexpr std::uint32_t unsupported_cop0_pc = base + 0x440U;
    constexpr std::array<std::uint32_t, 2U> unsupported_cop0_memory_opcodes{
        0xC0220000U, // LWC0 r2,0(r1)
        0xE0220000U  // SWC0 r2,0(r1)
    };
    constexpr std::array<std::uint32_t, 4U> unsupported_cop0_status_values{
        0U, 1U << 28U, cop0_status_ku_current,
        cop0_status_ku_current | (1U << 28U)
    };
    for (const auto opcode : unsupported_cop0_memory_opcodes) {
        for (const auto status_value : unsupported_cop0_status_values) {
            const bool user_mode = (status_value & cop0_status_ku_current) != 0U;
            const auto instruction_pc = user_mode ? 0x00010440U : unsupported_cop0_pc;
            state.reset();
            state.set_pc(instruction_pc);
            state.set_next_pc(instruction_pc + 4U);
            state.write_cop0(cop0_status, status_value);
            // Deliberately misaligned/unmapped effective address: CpU must
            // win before address checking or any memory-side effect.
            state.write_gpr(1U, 0x1F801003U);
            state.write_gpr(2U, 0xA5A55A5AU);
            if (memory.write32(instruction_pc, opcode) != MemoryAccess::success ||
                step_instruction(state, memory) != StepResult::exception_taken ||
                state.pc() != normal_vector ||
                state.read_cop0(cop0_epc) != instruction_pc ||
                (state.read_cop0(cop0_cause) & 0x7CU) != (11U << 2U) ||
                (state.read_cop0(cop0_cause) & (3U << 28U)) != 0U ||
                state.read_gpr(2U) != 0xA5A55A5AU ||
                state.in_delay_slot())
                return fail(__LINE__);
        }
    }


    // PS1 COP0 command decoding: TLB commands raise RI, command 10h is
    // RFE, and other command values retire as no-ops. Bit 5 is ignored.
    constexpr std::uint32_t cop0_command_pc = base + 0x480U;
    for (const auto command : {0x01U, 0x02U, 0x06U, 0x08U}) {
        state.reset();
        state.set_pc(cop0_command_pc);
        state.set_next_pc(cop0_command_pc + 4U);
        state.write_cop0(cop0_status, 0U);
        if (memory.write32(cop0_command_pc, 0x42000000U | command) !=
                MemoryAccess::success ||
            step_instruction(state, memory) != StepResult::exception_taken ||
            state.pc() != normal_vector ||
            state.read_cop0(cop0_epc) != cop0_command_pc ||
            (state.read_cop0(cop0_cause) & 0x7CU) != (10U << 2U))
            return fail(__LINE__);
    }

    // An unused COP0 command is inert with COP0 enabled and raises CpU
    // when issued from user mode with CU0 disabled.
    state.reset();
    state.set_pc(cop0_command_pc);
    state.set_next_pc(cop0_command_pc + 4U);
    state.write_cop0(cop0_status, 0U);
    if (memory.write32(cop0_command_pc, 0x42000000U) != MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::executed ||
        state.pc() != cop0_command_pc + 4U)
        return fail(__LINE__);

    constexpr std::uint32_t user_cop0_command_pc = 0x00010480U;
    state.reset();
    state.set_pc(user_cop0_command_pc);
    state.set_next_pc(user_cop0_command_pc + 4U);
    state.write_cop0(cop0_status, cop0_status_ku_current);
    if (memory.write32(user_cop0_command_pc, 0x42000000U) !=
            MemoryAccess::success ||
        step_instruction(state, memory) != StepResult::exception_taken ||
        state.pc() != normal_vector ||
        state.read_cop0(cop0_epc) != user_cop0_command_pc ||
        (state.read_cop0(cop0_cause) & 0x7CU) != (11U << 2U))
        return fail(__LINE__);

    // The PS1 interrupt-controller output is wired to COP0 Cause.IP2.
    // A masked CPU interrupt still appears in Cause, but cannot preempt until
    // Status.IEc and Status.IM2 are both enabled. Clearing I_STAT then removes
    // the external Cause line at the next bus-backed instruction boundary.
    {
        PsxBus bus{};
        CpuState bus_state{};
        constexpr std::uint32_t irq_pc = 0x80020000U;
        constexpr std::uint32_t irq_line = 1U << 3U; // DMA3
        constexpr std::uint32_t cause_ip2 = 1U << 10U;
        if (bus.write32(irq_pc, 0x24080007U) != MemoryAccess::success ||
            bus.write32(irq_pc + 4U, 0x24090009U) != MemoryAccess::success)
            return fail(__LINE__);
        bus.interrupts().write_mask(irq_line);
        bus.interrupts().request(irq_line);
        bus_state.set_pc(irq_pc);
        bus_state.set_next_pc(irq_pc + 4U);
        bus_state.write_cop0(cop0_status, 1U); // IEc set; IM2 masked.
        if (step_instruction(bus_state, bus) != StepResult::executed ||
            bus_state.read_gpr(8U) != 7U ||
            (bus_state.read_cop0(cop0_cause) & cause_ip2) == 0U)
            return fail(__LINE__);

        bus_state.write_cop0(cop0_status, 1U | cause_ip2);
        if (step_instruction(bus_state, bus) != StepResult::exception_taken ||
            bus_state.read_cop0(cop0_epc) != irq_pc + 4U ||
            (bus_state.read_cop0(cop0_cause) & cause_ip2) == 0U ||
            bus_state.pc() != normal_vector)
            return fail(__LINE__);

        bus.interrupts().write_status(InterruptController::valid_lines & ~irq_line);
        if (step_instruction(bus_state, bus) != StepResult::executed ||
            (bus_state.read_cop0(cop0_cause) & cause_ip2) != 0U)
            return fail(__LINE__);
    }

    return true;
}
