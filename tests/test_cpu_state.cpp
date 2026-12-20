#include <nemesis/mips/cpu_state.hpp>

#include <cstddef>
#include <cstdint>

auto test_cpu_state() -> bool {
    nemesis::mips::CpuState state{};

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

    state.set_hi(0xAABBCCDDU);
    state.set_lo(0x11223344U);
    state.set_pc(0x80010000U);
    state.set_next_pc(0x80010004U);
    state.write_cop0(12U, 0x00000001U);

    const bool preserved_queue = state.write_queue().size() == 1U &&
        state.write_queue().front() != nullptr &&
        state.write_queue().front()->address == 0x00000100U;
    state.reset();
    if (!preserved_queue || !state.write_queue().empty()) return false;

    return state.hi() == 0xAABBCCDDU &&
           state.lo() == 0x11223344U &&
           state.pc() == 0x80010000U &&
           state.next_pc() == 0x80010004U &&
           state.read_cop0(12U) == 0x00000001U &&
           state.write_queue().size() == 1U &&
           state.write_queue().front() != nullptr &&
           state.write_queue().front()->address == 0x00000100U;
}
