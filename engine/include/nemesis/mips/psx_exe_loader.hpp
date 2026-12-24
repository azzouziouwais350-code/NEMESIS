#pragma once

#include <nemesis/mips/cpu_state.hpp>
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

} // namespace nemesis::mips
