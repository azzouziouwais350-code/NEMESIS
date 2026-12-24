#include <nemesis/mips/psx_exe_loader.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <cstdint>

namespace nemesis::mips {

auto load_psx_exe(
    std::span<const std::byte> file,
    CpuState& state,
    GuestMemory& memory) noexcept -> PsxExeLoadResult {
    const auto parsed = parse_psx_exe(file);
    if (!parsed) {
        return {PsxExeLoadError::invalid_executable, parsed.error};
    }

    const auto& header = parsed.image.header;
    if ((header.entry_point & 3U) != 0U) {
        return {PsxExeLoadError::invalid_entry_point, PsxExeError::none};
    }

    std::uint64_t stack_top = 0U;
    if (header.stack_address != 0U) {
        stack_top = static_cast<std::uint64_t>(header.stack_address) +
            static_cast<std::uint64_t>(header.stack_offset);
        if (stack_top > 0xFFFFFFFFULL) {
            return {PsxExeLoadError::stack_overflow, PsxExeError::none};
        }
    }

    if (!memory.can_write(header.load_address, parsed.image.payload.size()) ||
        !memory.can_write(header.bss_address, header.bss_size)) {
        return {PsxExeLoadError::memory_unmapped, PsxExeError::none};
    }

    if (memory.write_bytes(header.load_address, parsed.image.payload) !=
            MemoryAccess::success ||
        memory.fill(header.bss_address, header.bss_size, std::byte{0}) !=
            MemoryAccess::success) {
        return {PsxExeLoadError::memory_unmapped, PsxExeError::none};
    }

    const auto caller_sp = state.read_gpr(29U);
    const auto caller_fp = state.read_gpr(30U);
    state.reset();
    state.write_gpr(28U, header.global_pointer);
    if (header.stack_address != 0U) {
        const auto initial_stack = static_cast<std::uint32_t>(stack_top);
        state.write_gpr(29U, initial_stack);
        state.write_gpr(30U, initial_stack);
    } else {
        state.write_gpr(29U, caller_sp);
        state.write_gpr(30U, caller_fp);
    }
    state.set_pc(header.entry_point);
    state.set_next_pc(header.entry_point + 4U);

    return {};
}

auto load_psx_exe(
    std::span<const std::byte> file,
    CpuState& state,
    PsxBus& bus) noexcept -> PsxExeLoadResult {
    return load_psx_exe(file, state, bus.memory());
}

} // namespace nemesis::mips
