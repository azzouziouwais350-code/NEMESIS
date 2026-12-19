#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/interpreter.hpp>

#include <cstdint>

auto test_mips_memory() -> bool {
    using nemesis::mips::CpuState;
    using nemesis::mips::GuestMemory;
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::StepResult;
    using nemesis::mips::decode;
    using nemesis::mips::execute_instruction;

    GuestMemory memory;
    constexpr std::uint32_t base = 0x80010000U;

    if (memory.write32(base, 0x89ABCDEFU) != MemoryAccess::success) return false;
    std::uint32_t word = 0U;
    if (memory.read32(0x00210000U, word) != MemoryAccess::success ||
        word != 0x89ABCDEFU) return false;

    if (memory.write8(0x1F800000U, 0xA5U) != MemoryAccess::success) return false;
    std::uint8_t scratch = 0U;
    if (memory.read8(0x1F800000U, scratch) != MemoryAccess::success ||
        scratch != 0xA5U) return false;

    CpuState state{};
    state.set_pc(0x80020000U);
    state.set_next_pc(0x80020004U);
    state.write_gpr(1U, base);
    state.write_gpr(2U, 0xDEADBEEFU);

    // LW is delayed by one instruction: the immediately following instruction
    // observes the old value, then the loaded value becomes architecturally visible.
    if (execute_instruction(state, decode(0x8C220000U), memory) != StepResult::executed ||
        state.read_gpr(2U) != 0xDEADBEEFU || !state.has_pending_load()) return false;
    if (execute_instruction(state, decode(0x00401821U), memory) != StepResult::executed ||
        state.read_gpr(3U) != 0xDEADBEEFU ||
        state.read_gpr(2U) != 0x89ABCDEFU || state.has_pending_load()) return false;
    if (execute_instruction(state, decode(0x00402021U), memory) != StepResult::executed ||
        state.read_gpr(4U) != 0x89ABCDEFU) return false;

    // Signed and unsigned byte loads.
    if (memory.write8(base + 8U, 0x80U) != MemoryAccess::success) return false;
    if (execute_instruction(state, decode(0x80220008U), memory) != StepResult::executed ||
        !state.has_pending_load()) return false;
    if (execute_instruction(state, decode(0x00000000U), memory) != StepResult::executed ||
        state.read_gpr(2U) != 0xFFFFFF80U) return false;
    if (execute_instruction(state, decode(0x90220008U), memory) != StepResult::executed)
        return false;
    if (execute_instruction(state, decode(0x00000000U), memory) != StepResult::executed ||
        state.read_gpr(2U) != 0x00000080U) return false;

    // Halfword sign extension and aligned word store.
    if (memory.write16(base + 10U, 0x8001U) != MemoryAccess::success) return false;
    if (execute_instruction(state, decode(0x8422000AU), memory) != StepResult::executed)
        return false;
    if (execute_instruction(state, decode(0x00000000U), memory) != StepResult::executed ||
        state.read_gpr(2U) != 0xFFFF8001U) return false;

    state.write_gpr(2U, 0x12345678U);
    if (execute_instruction(state, decode(0xAC22000CU), memory) != StepResult::executed)
        return false;
    if (memory.read32(base + 12U, word) != MemoryAccess::success ||
        word != 0x12345678U) return false;

    // Alignment faults and unmapped BIOS/MMIO accesses are reported, not silently emulated.
    const auto old_pc = state.pc();
    const auto old_next_pc = state.next_pc();
    if (execute_instruction(state, decode(0x8C220001U), memory) != StepResult::address_error ||
        state.pc() != old_pc || state.next_pc() != old_next_pc) return false;
    state.write_gpr(1U, 0xBFC00000U);
    if (execute_instruction(state, decode(0x8C220000U), memory) != StepResult::unmapped_memory)
        return false;

    return true;
}
