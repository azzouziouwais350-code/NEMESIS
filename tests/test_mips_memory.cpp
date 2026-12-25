#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/mips/interpreter.hpp>

#include <cstdint>
#include <iostream>

auto test_mips_memory() -> bool {
    const auto fail = [](int line) { std::cerr << "[FAIL] MIPS memory line " << line << std::endl; return false; };
    using nemesis::mips::CpuState;
    using nemesis::mips::GuestMemory;
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::StepResult;
    using nemesis::mips::decode;
    using nemesis::mips::execute_instruction;

    GuestMemory memory;
    constexpr std::uint32_t base = 0x80010000U;

    // Range preflight must preserve the complete RAM mirror window while
    // rejecting spans that cross into unmapped space or wrap the 32-bit bus.
    if (!memory.can_write(0x80000000U, 0x00800000U) ||
        memory.can_write(0x80000000U, 0x00800001U) ||
        !memory.can_write(0x9F8003FFU, 1U) ||
        memory.can_write(0x9F8003FFU, 2U) ||
        memory.can_write(0xBF800000U, 1U) ||
        memory.can_write(0xFFFFFFFFU, 2U) ||
        !memory.can_write(0xFFFFFFFFU, 0U))
        return fail(__LINE__);

    if (memory.write32(base, 0x89ABCDEFU) != MemoryAccess::success) return fail(__LINE__);
    std::uint32_t word = 0U;
    if (memory.read32(0x00210000U, word) != MemoryAccess::success ||
        word != 0x89ABCDEFU) return fail(__LINE__);

    if (memory.write8(0x1F800000U, 0xA5U) != MemoryAccess::success) return fail(__LINE__);
    std::uint8_t scratch = 0U;
    if (memory.read8(0x1F800000U, scratch) != MemoryAccess::success ||
        scratch != 0xA5U) return fail(__LINE__);

    CpuState state{};
    state.set_pc(0x80020000U);
    state.set_next_pc(0x80020004U);
    state.write_gpr(1U, base);
    state.write_gpr(2U, 0xDEADBEEFU);

    // LW is delayed by one instruction: the immediately following instruction
    // observes the old value, then the loaded value becomes architecturally visible.
    if (execute_instruction(state, decode(0x8C220000U), memory) != StepResult::executed ||
        state.read_gpr(2U) != 0xDEADBEEFU || !state.has_pending_load()) return fail(__LINE__);
    if (execute_instruction(state, decode(0x00401821U), memory) != StepResult::executed ||
        state.read_gpr(3U) != 0xDEADBEEFU ||
        state.read_gpr(2U) != 0x89ABCDEFU || state.has_pending_load()) return fail(__LINE__);
    if (execute_instruction(state, decode(0x00402021U), memory) != StepResult::executed ||
        state.read_gpr(4U) != 0x89ABCDEFU) return fail(__LINE__);

    // Signed and unsigned byte loads.
    if (memory.write8(base + 8U, 0x80U) != MemoryAccess::success) return fail(__LINE__);
    if (execute_instruction(state, decode(0x80220008U), memory) != StepResult::executed ||
        !state.has_pending_load()) return fail(__LINE__);
    if (execute_instruction(state, decode(0x00000000U), memory) != StepResult::executed ||
        state.read_gpr(2U) != 0xFFFFFF80U) return fail(__LINE__);
    if (execute_instruction(state, decode(0x90220008U), memory) != StepResult::executed)
        return fail(__LINE__);
    if (execute_instruction(state, decode(0x00000000U), memory) != StepResult::executed ||
        state.read_gpr(2U) != 0x00000080U) return fail(__LINE__);

    // Halfword sign extension and aligned word store.
    if (memory.write16(base + 10U, 0x8001U) != MemoryAccess::success) return fail(__LINE__);
    if (execute_instruction(state, decode(0x8422000AU), memory) != StepResult::executed)
        return fail(__LINE__);
    if (execute_instruction(state, decode(0x00000000U), memory) != StepResult::executed ||
        state.read_gpr(2U) != 0xFFFF8001U) return fail(__LINE__);

    state.write_gpr(2U, 0x12345678U);
    if (execute_instruction(state, decode(0xAC22000CU), memory) != StepResult::executed)
        return fail(__LINE__);
    if (memory.read32(base + 12U, word) != MemoryAccess::success ||
        word != 0x12345678U) return fail(__LINE__);

    // Unsigned halfword load.
    if (execute_instruction(state, decode(0x9422000AU), memory) != StepResult::executed)
        return fail(__LINE__);
    if (execute_instruction(state, decode(0x00000000U), memory) != StepResult::executed ||
        state.read_gpr(2U) != 0x00008001U) return fail(__LINE__);

    // Byte and halfword stores.
    state.write_gpr(2U, 0x12345678U);
    if (execute_instruction(state, decode(0xA0220014U), memory) != StepResult::executed)
        return fail(__LINE__);
    if (memory.read8(base + 20U, scratch) != MemoryAccess::success || scratch != 0x78U)
        return fail(__LINE__);
    if (execute_instruction(state, decode(0xA4220016U), memory) != StepResult::executed)
        return fail(__LINE__);
    std::uint16_t half = 0U;
    if (memory.read16(base + 22U, half) != MemoryAccess::success || half != 0x5678U)
        return fail(__LINE__);

    // Little-endian unaligned merge instructions: verify every byte lane.
    constexpr std::uint32_t merge_address = base + 16U;
    constexpr std::uint32_t original_register = 0xAABBCCDDU;
    constexpr std::uint32_t source_word = 0x11223344U;
    constexpr std::uint32_t lwl_expected[4] = {
        0x44BBCCDDU, 0x3344CCDDU, 0x223344DDU, 0x11223344U
    };
    constexpr std::uint32_t lwr_expected[4] = {
        0x11223344U, 0xAA112233U, 0xAABB1122U, 0xAABBCC11U
    };
    constexpr std::uint32_t swl_expected[4] = {
        0xAABBCC11U, 0xAABB1122U, 0xAA112233U, 0x11223344U
    };
    constexpr std::uint32_t swr_expected[4] = {
        0x11223344U, 0x223344DDU, 0x3344CCDDU, 0x44BBCCDDU
    };
    for (std::uint32_t lane = 0; lane < 4U; ++lane) {
        if (memory.write32(merge_address, source_word) != MemoryAccess::success)
            return fail(__LINE__);
        state.write_gpr(2U, original_register);
        if (execute_instruction(state, decode(0x88220010U | lane), memory) !=
                StepResult::executed ||
            execute_instruction(state, decode(0x00000000U), memory) != StepResult::executed) {
            std::cerr << "LWL execution failed at lane " << lane << std::endl;
            return fail(__LINE__);
        }
        if (state.read_gpr(2U) != lwl_expected[lane]) {
            std::cerr << "LWL lane " << lane << " expected 0x" << std::hex
                      << lwl_expected[lane] << " got 0x" << state.read_gpr(2U)
                      << std::dec << std::endl;
            return fail(__LINE__);
        }

        state.write_gpr(2U, original_register);
        if (execute_instruction(state, decode(0x98220010U | lane), memory) !=
                StepResult::executed ||
            execute_instruction(state, decode(0x00000000U), memory) != StepResult::executed ||
            state.read_gpr(2U) != lwr_expected[lane]) return fail(__LINE__);

        if (memory.write32(merge_address, 0xAABBCCDDU) != MemoryAccess::success)
            return fail(__LINE__);
        state.write_gpr(2U, source_word);
        if (execute_instruction(state, decode(0xA8220010U | lane), memory) !=
                StepResult::executed ||
            memory.read32(merge_address, word) != MemoryAccess::success ||
            word != swl_expected[lane]) return fail(__LINE__);

        if (memory.write32(merge_address, 0xAABBCCDDU) != MemoryAccess::success)
            return fail(__LINE__);
        if (execute_instruction(state, decode(0xB8220010U | lane), memory) !=
                StepResult::executed ||
            memory.read32(merge_address, word) != MemoryAccess::success ||
            word != swr_expected[lane]) return fail(__LINE__);
    }

    // The canonical little-endian unaligned-word sequence issues LWL and
    // LWR back-to-back. The second merge must use the first load's pending
    // value, not the stale architectural GPR value.
    if (memory.write32(base + 4U, 0x55667788U) != MemoryAccess::success ||
        memory.write32(base + 8U, 0x11223344U) != MemoryAccess::success)
        return fail(__LINE__);
    state.write_gpr(1U, base);
    state.write_gpr(2U, 0xAABBCCDDU);
    if (execute_instruction(state, decode(0x88220004U), memory) !=
            StepResult::executed ||
        !state.has_pending_load() ||
        state.pending_load_register() != 2U ||
        state.pending_load_value() != 0x88667788U ||
        state.read_gpr(2U) != 0xAABBCCDDU)
        return fail(__LINE__);
    if (execute_instruction(state, decode(0x98220001U), memory) !=
            StepResult::executed ||
        !state.has_pending_load() ||
        state.pending_load_register() != 2U ||
        state.pending_load_value() != 0x88112233U ||
        state.read_gpr(2U) != 0x88667788U)
        return fail(__LINE__);
    if (execute_instruction(state, decode(0x00000000U), memory) !=
            StepResult::executed ||
        state.has_pending_load() ||
        state.read_gpr(2U) != 0x88112233U)
        return fail(__LINE__);

    // Alignment faults and unmapped BIOS/MMIO accesses are reported, not silently emulated.
    const auto old_pc = state.pc();
    const auto old_next_pc = state.next_pc();
    if (execute_instruction(state, decode(0x8C220001U), memory) != StepResult::address_error ||
        state.pc() != old_pc || state.next_pc() != old_next_pc) return fail(__LINE__);
    state.write_gpr(1U, 0xBFC00000U);
    if (execute_instruction(state, decode(0x8C220000U), memory) != StepResult::unmapped_memory)
        return fail(__LINE__);

    return true;
}
