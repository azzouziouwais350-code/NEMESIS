#include <nemesis/mips/interpreter.hpp>

#include <cstdint>
#include <iostream>

auto test_mips_interpreter() -> bool {
    using nemesis::mips::CpuState;
    using nemesis::mips::StepResult;
    using nemesis::mips::decode;
    using nemesis::mips::execute_instruction;

    const auto require = [](bool condition, const char* stage) {
        if (!condition) {
            std::cerr << "[FAIL] MIPS interpreter: " << stage << std::endl;
        }
        return condition;
    };

    CpuState state{};
    state.set_pc(0x80010000U);
    state.set_next_pc(0x80010004U);

    if (!require(execute_instruction(state, decode(0x24080005U)) == StepResult::executed &&
        state.read_gpr(8U) == 5U && state.pc() == 0x80010004U &&
        state.next_pc() == 0x80010008U, "ADDIU")) return false;

    if (!require(execute_instruction(state, decode(0x01084821U)) == StepResult::executed &&
        state.read_gpr(9U) == 10U, "ADDU")) return false;

    state.write_gpr(10U, 0x7FFFFFFFU);
    const auto old_pc = state.pc();
    const auto old_next_pc = state.next_pc();
    if (!require(execute_instruction(state, decode(0x214A0001U)) ==
            StepResult::arithmetic_overflow &&
        state.read_gpr(10U) == 0x7FFFFFFFU &&
        state.pc() == old_pc && state.next_pc() == old_next_pc, "ADDI overflow")) return false;

    if (!require(execute_instruction(state, decode(0x11080002U)) == StepResult::executed &&
        state.pc() == old_next_pc && state.next_pc() == old_next_pc + 8U &&
        state.in_delay_slot(), "taken BEQ")) return false;

    if (!require(execute_instruction(state, decode(0x240B0007U)) == StepResult::executed &&
        state.read_gpr(11U) == 7U && state.pc() == old_next_pc + 8U &&
        state.next_pc() == old_next_pc + 12U && !state.in_delay_slot(),
        "taken BEQ delay slot")) return false;

    state.set_pc(0x80020000U);
    state.set_next_pc(0x80020004U);
    state.set_in_delay_slot(true);
    if (!require(execute_instruction(state, decode(0x08000000U)) ==
            StepResult::control_transfer_in_delay_slot &&
        state.pc() == 0x80020000U && state.next_pc() == 0x80020004U,
        "control transfer in delay slot")) return false;

    state.set_in_delay_slot(false);
    state.set_pc(0x80030000U);
    state.set_next_pc(0x80030004U);
    if (!require(execute_instruction(state, decode(0x14000002U)) == StepResult::executed &&
        state.in_delay_slot() && state.next_pc() == 0x80030008U,
        "not-taken BNE")) return false;
    if (!require(execute_instruction(state, decode(0x00000000U)) == StepResult::executed &&
        state.pc() == 0x80030008U && !state.in_delay_slot(),
        "not-taken BNE delay slot")) return false;

    state.set_pc(0x80020000U);
    state.set_next_pc(0x80020004U);
    if (!require(execute_instruction(state, decode(0x0C001234U)) == StepResult::executed &&
        state.read_gpr(31U) == 0x80020008U &&
        state.next_pc() == 0x800048D0U && state.in_delay_slot(), "JAL")) return false;
    if (!require(execute_instruction(state, decode(0x00000000U)) == StepResult::executed &&
        state.pc() == 0x800048D0U && state.next_pc() == 0x800048D4U,
        "JAL delay slot")) return false;

    // R3000A signed/unsigned multiply and divide update HI/LO.
    state.set_pc(0x80040000U);
    state.set_next_pc(0x80040004U);
    state.write_gpr(8U, 0xFFFFFFF9U); // -7
    state.write_gpr(9U, 3U);
    if (!require(execute_instruction(state, decode(0x01090018U)) ==
            StepResult::executed && state.hi() == 0xFFFFFFFFU &&
            state.lo() == 0xFFFFFFEBU, "MULT signed")) return false;
    if (!require(execute_instruction(state, decode(0x01090019U)) ==
            StepResult::executed && state.hi() == 2U &&
            state.lo() == 0xFFFFFFEBU, "MULTU unsigned")) return false;
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 0xFFFFFFFFU &&
            state.lo() == 0xFFFFFFFEU, "DIV signed")) return false;
    if (!require(execute_instruction(state, decode(0x0109001BU)) ==
            StepResult::executed && state.hi() == 1U &&
            state.lo() == 0x55555553U, "DIVU unsigned")) return false;

    state.write_gpr(9U, 0U);
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 0xFFFFFFF9U &&
            state.lo() == 1U, "DIV by zero signed")) return false;
    if (!require(execute_instruction(state, decode(0x0109001BU)) ==
            StepResult::executed && state.hi() == 0xFFFFFFF9U &&
            state.lo() == 0xFFFFFFFFU, "DIVU by zero")) return false;

    state.write_gpr(8U, 0x80000000U);
    state.write_gpr(9U, 0xFFFFFFFFU);
    if (!require(execute_instruction(state, decode(0x0109001AU)) ==
            StepResult::executed && state.hi() == 0U &&
            state.lo() == 0x80000000U, "DIV signed overflow")) return false;

    const auto unsupported_pc = state.pc();
    const auto unsupported_next_pc = state.next_pc();
    if (!require(execute_instruction(state, decode(0x8FA80010U)) ==
            StepResult::unsupported_instruction &&
        state.pc() == unsupported_pc && state.next_pc() == unsupported_next_pc,
        "unimplemented load remains unsupported")) return false;

    return true;
}
