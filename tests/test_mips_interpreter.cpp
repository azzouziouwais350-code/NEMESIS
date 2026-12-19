#include <nemesis/mips/interpreter.hpp>

#include <cstdint>

auto test_mips_interpreter() -> bool {
    using nemesis::mips::CpuState;
    using nemesis::mips::StepResult;
    using nemesis::mips::decode;
    using nemesis::mips::execute_instruction;

    CpuState state{};
    state.set_pc(0x80010000U);
    state.set_next_pc(0x80010004U);

    if (execute_instruction(state, decode(0x24080005U)) != StepResult::executed ||
        state.read_gpr(8U) != 5U || state.pc() != 0x80010004U ||
        state.next_pc() != 0x80010008U) return false;

    if (execute_instruction(state, decode(0x01084821U)) != StepResult::executed ||
        state.read_gpr(9U) != 10U) return false;

    state.write_gpr(10U, 0x7FFFFFFFU);
    const auto old_pc = state.pc();
    const auto old_next_pc = state.next_pc();
    if (execute_instruction(state, decode(0x214A0001U)) !=
            StepResult::arithmetic_overflow ||
        state.read_gpr(10U) != 0x7FFFFFFFU ||
        state.pc() != old_pc || state.next_pc() != old_next_pc) return false;

    // BEQ $t0,$t0,+2: the next instruction is always the delay slot.
    if (execute_instruction(state, decode(0x11080002U)) != StepResult::executed ||
        state.pc() != old_next_pc || state.next_pc() != old_next_pc + 8U ||
        !state.in_delay_slot()) return false;

    // The delay-slot instruction executes before control reaches the target.
    if (execute_instruction(state, decode(0x240B0007U)) != StepResult::executed ||
        state.read_gpr(11U) != 7U ||
        state.pc() != old_next_pc + 8U ||
        state.next_pc() != old_next_pc + 12U ||
        state.in_delay_slot()) return false;

    // A control transfer in a delay slot is deliberately rejected as unpredictable.
    state.set_pc(0x80020000U);
    state.set_next_pc(0x80020004U);
    state.set_in_delay_slot(true);
    if (execute_instruction(state, decode(0x08000000U)) !=
            StepResult::control_transfer_in_delay_slot ||
        state.pc() != 0x80020000U || state.next_pc() != 0x80020004U) return false;

    // A non-taken branch still executes its delay slot before falling through.
    state.set_pc(0x80030000U);
    state.set_next_pc(0x80030004U);
    if (execute_instruction(state, decode(0x14000002U)) != StepResult::executed ||
        !state.in_delay_slot() || state.next_pc() != 0x80030008U) return false;
    if (execute_instruction(state, decode(0x00000000U)) != StepResult::executed ||
        state.pc() != 0x80030008U || state.in_delay_slot()) return false;

    // JAL writes the return address and transfers after its delay slot.
    state.set_pc(0x80020000U);
    state.set_next_pc(0x80020004U);
    if (execute_instruction(state, decode(0x0C001234U)) != StepResult::executed ||
        state.read_gpr(31U) != 0x80020008U ||
        state.next_pc() != 0x800048D0U || !state.in_delay_slot()) return false;
    if (execute_instruction(state, decode(0x00000000U)) != StepResult::executed ||
        state.pc() != 0x800048D0U || state.next_pc() != 0x800048D4U) return false;

    // Memory instructions are decoded but not yet executable in this stage.
    const auto unsupported_pc = state.pc();
    const auto unsupported_next_pc = state.next_pc();
    if (execute_instruction(state, decode(0x8FA80010U)) !=
        StepResult::unsupported_instruction ||
        state.pc() != unsupported_pc || state.next_pc() != unsupported_next_pc) return false;

    return true;
}
