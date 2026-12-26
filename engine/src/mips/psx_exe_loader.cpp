#include <nemesis/mips/psx_exe_loader.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <array>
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
    const auto load_begin = static_cast<std::uint64_t>(header.load_address);
    const auto load_end = load_begin +
        static_cast<std::uint64_t>(parsed.image.payload.size());
    if ((header.entry_point & 3U) != 0U ||
        static_cast<std::uint64_t>(header.entry_point) < load_begin ||
        static_cast<std::uint64_t>(header.entry_point) >= load_end) {
        return {PsxExeLoadError::invalid_entry_point, PsxExeError::none};
    }

    std::uint64_t stack_top = 0U;
    if (header.stack_address != 0U) {
        stack_top = static_cast<std::uint64_t>(header.stack_address) +
            static_cast<std::uint64_t>(header.stack_offset);
        if (stack_top > 0xFFFFFFFFULL) {
            return {PsxExeLoadError::stack_overflow, PsxExeError::none};
        }
        // The initial SP is the first address above the stack. Validate the
        // final word below it so malformed headers cannot publish an
        // executable with a stack outside guest RAM/scratchpad.
        if (stack_top < sizeof(std::uint32_t) ||
            !memory.can_write(
                static_cast<std::uint32_t>(stack_top - sizeof(std::uint32_t)),
                sizeof(std::uint32_t))) {
            return {PsxExeLoadError::memory_unmapped, PsxExeError::none};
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


auto load_psx_exe_from_disc(
    CdromSectorSource& source,
    std::uint8_t data_track_number,
    CpuState& state,
    PsxBus& bus,
    std::span<std::uint8_t> directory_scratch,
    std::span<std::uint8_t> system_cnf_scratch,
    std::span<std::byte> executable_buffer) noexcept -> PsxDiscBootResult {
    std::uint32_t track_start_lba = 0U;
    if (!source.get_track_start_lba(data_track_number, track_start_lba))
        return {PsxDiscBootError::track_not_found};

    const auto executable_bytes = std::span<std::uint8_t>(
        reinterpret_cast<std::uint8_t*>(executable_buffer.data()),
        executable_buffer.size());
    nemesis::disc::Iso9660BootExecutableInfo boot_info{};
    const auto read_sector = [&source, track_start_lba](
        std::uint32_t iso_lba,
        std::span<std::uint8_t, 2048U> destination) noexcept -> bool {
        if (iso_lba > 0xFFFFFFFFU - track_start_lba) return false;
        return source.read_user_data_sector(
            track_start_lba + iso_lba, destination);
    };
    const auto iso_error = nemesis::disc::read_iso9660_boot_executable(
        read_sector, directory_scratch, system_cnf_scratch,
        executable_bytes, boot_info);
    if (iso_error != nemesis::disc::Iso9660Error::none)
        return {PsxDiscBootError::iso_discovery_failed, iso_error, {},
                boot_info.executable_size};

    const auto exe_file = std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(executable_buffer.data()),
        boot_info.executable_size);
    const auto load_result = load_psx_exe(exe_file, state, bus);
    if (!load_result)
        return {PsxDiscBootError::executable_load_failed,
                nemesis::disc::Iso9660Error::none, load_result,
                boot_info.executable_size};
    return {PsxDiscBootError::none, nemesis::disc::Iso9660Error::none,
            load_result, boot_info.executable_size};
}

auto load_psx_exe_from_disc(
    CdromSectorSource& source,
    CpuState& state,
    PsxBus& bus,
    std::span<std::uint8_t> directory_scratch,
    std::span<std::uint8_t> system_cnf_scratch,
    std::span<std::byte> executable_buffer) noexcept -> PsxDiscBootResult {
    std::uint8_t first_track = 0U;
    std::uint8_t last_track = 0U;
    if (!source.get_track_range(first_track, last_track) ||
        first_track == 0U || last_track < first_track)
        return {PsxDiscBootError::track_not_found};

    std::array<std::uint8_t, 2048U> probe{};
    for (std::uint16_t number = first_track;
         number <= static_cast<std::uint16_t>(last_track); ++number) {
        const auto track = static_cast<std::uint8_t>(number);
        std::uint32_t start_lba = 0U;
        if (!source.get_track_start_lba(track, start_lba)) continue;
        if (!source.read_user_data_sector(start_lba, probe)) continue;
        return load_psx_exe_from_disc(
            source, track, state, bus, directory_scratch,
            system_cnf_scratch, executable_buffer);
    }
    return {PsxDiscBootError::track_not_found};
}

} // namespace nemesis::mips
