#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace nemesis {

inline constexpr std::size_t psx_exe_header_size = 0x800;

enum class PsxExeError : std::uint8_t {
    none,
    file_too_small,
    invalid_magic,
    payload_too_small,
    load_range_overflow
};

struct PsxExeHeader {
    std::uint32_t entry_point{};
    std::uint32_t global_pointer{};
    std::uint32_t load_address{};
    std::uint32_t load_size{};
    std::uint32_t reserved_address{};
    std::uint32_t reserved_size{};
    std::uint32_t bss_address{};
    std::uint32_t bss_size{};
    std::uint32_t stack_address{};
    std::uint32_t stack_offset{};
};

struct PsxExeView {
    PsxExeHeader header{};
    std::span<const std::byte> payload{};
};

struct PsxExeParseResult {
    PsxExeError error{PsxExeError::none};
    PsxExeView image{};

    [[nodiscard]] explicit operator bool() const noexcept {
        return error == PsxExeError::none;
    }
};

// Parses the standard 0x800-byte PS-X EXE header without copying the payload.
// The returned payload span refers to the caller-owned input buffer.
[[nodiscard]] auto parse_psx_exe(std::span<const std::byte> file) noexcept
    -> PsxExeParseResult;

} // namespace nemesis
