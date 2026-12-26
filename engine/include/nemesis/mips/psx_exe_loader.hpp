#pragma once

#include <nemesis/mips/cpu_state.hpp>
#include <nemesis/mips/cdrom_sector_source.hpp>
#include <nemesis/disc/iso9660.hpp>
#include <nemesis/mips/guest_memory.hpp>
#include <nemesis/psx_exe.hpp>

#include <span>

namespace nemesis::mips {

class PsxBus;

enum class PsxExeLoadError : unsigned char {
    none,
    invalid_executable,
    invalid_entry_point,
    stack_overflow,
    memory_unmapped
};

struct PsxExeLoadResult final {
    PsxExeLoadError error{PsxExeLoadError::none};
    PsxExeError parse_error{PsxExeError::none};

    [[nodiscard]] explicit operator bool() const noexcept {
        return error == PsxExeLoadError::none;
    }
};

// Loads the executable payload and zeroes BSS. This does not load a BIOS,
// initialize hardware devices, or mount the source disc.
[[nodiscard]] auto load_psx_exe(
    std::span<const std::byte> file,
    CpuState& state,
    GuestMemory& memory) noexcept -> PsxExeLoadResult;

// Full-machine overload: loads through the RAM owned by PsxBus so the
// executable can be stepped immediately with the timed bus interpreter.
[[nodiscard]] auto load_psx_exe(
    std::span<const std::byte> file,
    CpuState& state,
    PsxBus& bus) noexcept -> PsxExeLoadResult;


enum class PsxDiscBootError : unsigned char {
    none,
    disc_not_loaded,
    track_not_found,
    iso_discovery_failed,
    executable_load_failed
};

struct PsxDiscBootResult final {
    PsxDiscBootError error{PsxDiscBootError::none};
    nemesis::disc::Iso9660Error iso_error{nemesis::disc::Iso9660Error::none};
    PsxExeLoadResult executable_result{};
    std::uint32_t executable_size{};

    [[nodiscard]] explicit operator bool() const noexcept {
        return error == PsxDiscBootError::none;
    }
};

// Resolve SYSTEM.CNF and its BOOT target from one data track, read the
// executable through the decoded CD-ROM sector source, then hand it to the
// existing PS-X EXE loader. This is a direct EXE handoff, not BIOS execution.
// All working buffers are caller-owned and bounded.
// Select the first TOC track that exposes readable user data, then perform
// the same bounded ISO/SYSTEM.CNF/PS-X EXE discovery.
[[nodiscard]] auto load_psx_exe_from_disc(
    CdromSectorSource& source,
    CpuState& state,
    PsxBus& bus,
    std::span<std::uint8_t> directory_scratch,
    std::span<std::uint8_t> system_cnf_scratch,
    std::span<std::byte> executable_buffer) noexcept -> PsxDiscBootResult;

// Explicit-track overload for callers that already selected a data track.
[[nodiscard]] auto load_psx_exe_from_disc(
    CdromSectorSource& source,
    std::uint8_t data_track_number,
    CpuState& state,
    PsxBus& bus,
    std::span<std::uint8_t> directory_scratch,
    std::span<std::uint8_t> system_cnf_scratch,
    std::span<std::byte> executable_buffer) noexcept -> PsxDiscBootResult;

} // namespace nemesis::mips
