#include <nemesis/mips/exception.hpp>
#include <nemesis/mips/interpreter.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <cstdint>

namespace {
constexpr auto i_type(
    std::uint32_t opcode, std::uint32_t rs, std::uint32_t rt,
    std::uint16_t immediate) noexcept -> std::uint32_t {
    return (opcode << 26U) | (rs << 21U) | (rt << 16U) | immediate;
}
}

auto test_mips_bus_execution() -> bool {
    using namespace nemesis::mips;
    constexpr std::uint32_t code = 0x80010000U;
    constexpr std::uint32_t i_stat = 0x1F801070U;
    constexpr std::uint32_t i_mask = 0x1F801074U;
    constexpr std::uint32_t vblank = 1U;

    PsxBus bus{};
    CpuState state{};
    state.set_pc(code);
    state.set_next_pc(code + 4U);
    state.write_gpr(1U, i_stat);
    bus.interrupts().request(vblank);

    // LH reads I_STAT through the CPU bus and obeys the R3000A load delay.
    if (bus.write32(code, i_type(0x21U, 1U, 2U, 0U)) != MemoryAccess::success ||
        bus.write32(code + 4U, 0U) != MemoryAccess::success) return false;
    if (step_instruction(state, bus) != StepResult::executed ||
        !state.has_pending_load() || state.read_gpr(2U) != 0U) return false;
    if (step_instruction(state, bus) != StepResult::executed ||
        state.has_pending_load() || state.read_gpr(2U) != vblank) return false;

    // SH writes I_MASK through the same bus abstraction.
    state.set_pc(code + 8U);
    state.set_next_pc(code + 12U);
    state.write_gpr(1U, i_mask);
    state.write_gpr(3U, static_cast<std::uint32_t>(vblank));
    if (bus.write32(code + 8U, i_type(0x29U, 1U, 3U, 0U)) !=
        MemoryAccess::success) return false;
    if (step_instruction(state, bus) != StepResult::executed ||
        bus.interrupts().mask() != vblank) return false;

    // A masked-in hardware IRQ is reflected into COP0 Cause.IP2 and taken
    // through the normal R3000A exception path at the next instruction boundary.
    state.set_pc(code + 12U);
    state.set_next_pc(code + 16U);
    state.write_cop0(cop0_status, 0x00000401U); // IEc + IM2
    if (bus.write32(code + 12U, 0x24040001U) != MemoryAccess::success) return false;
    if (step_instruction(state, bus) != StepResult::exception_taken ||
        state.pc() != 0x80000080U ||
        (state.read_cop0(cop0_cause) & (1U << 10U)) == 0U ||
        (state.read_cop0(cop0_cause) & 0x7CU) != 0U ||
        state.read_cop0(cop0_epc) != code + 12U ||
        state.read_gpr(4U) != 0U) return false;

    return true;
}
