#include <nemesis/psx_exe.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace {

auto write_u32_le(std::span<std::byte> bytes, std::size_t offset,
                  std::uint32_t value) -> void {
    bytes[offset] = static_cast<std::byte>(value & 0xFFU);
    bytes[offset + 1] = static_cast<std::byte>((value >> 8U) & 0xFFU);
    bytes[offset + 2] = static_cast<std::byte>((value >> 16U) & 0xFFU);
    bytes[offset + 3] = static_cast<std::byte>((value >> 24U) & 0xFFU);
}

auto make_fixture() -> std::array<std::byte, nemesis::psx_exe_header_size + 16> {
    std::array<std::byte, nemesis::psx_exe_header_size + 16> bytes{};
    constexpr char magic[] = "PS-X EXE";
    for (std::size_t i = 0; i < sizeof(magic) - 1; ++i) {
        bytes[i] = static_cast<std::byte>(magic[i]);
    }
    write_u32_le(bytes, 0x10, 0x80011BD0U);
    write_u32_le(bytes, 0x14, 0U);
    write_u32_le(bytes, 0x18, 0x80010000U);
    write_u32_le(bytes, 0x1C, 16U);
    return bytes;
}

} // namespace

auto test_psx_exe() -> bool {
    auto valid = make_fixture();
    const auto parsed = nemesis::parse_psx_exe(valid);
    if (!parsed || parsed.image.header.entry_point != 0x80011BD0U ||
        parsed.image.header.load_address != 0x80010000U ||
        parsed.image.header.load_size != 16U ||
        parsed.image.payload.size() != 16U) {
        return false;
    }

    auto short_file = std::span<const std::byte>{valid}.first(32);
    if (nemesis::parse_psx_exe(short_file).error !=
        nemesis::PsxExeError::file_too_small) {
        return false;
    }

    auto bad_magic = valid;
    bad_magic[0] = std::byte{'X'};
    if (nemesis::parse_psx_exe(bad_magic).error !=
        nemesis::PsxExeError::invalid_magic) {
        return false;
    }

    auto truncated_payload = valid;
    write_u32_le(truncated_payload, 0x1C, 17U);
    if (nemesis::parse_psx_exe(truncated_payload).error !=
        nemesis::PsxExeError::payload_too_small) {
        return false;
    }

    auto overflow = valid;
    write_u32_le(overflow, 0x18, 0xFFFFFFF8U);
    write_u32_le(overflow, 0x1C, 16U);
    if (nemesis::parse_psx_exe(overflow).error !=
        nemesis::PsxExeError::load_range_overflow) {
        return false;
    }

    return true;
}
