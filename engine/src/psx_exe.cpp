#include <nemesis/psx_exe.hpp>

#include <limits>

namespace nemesis {
namespace {

[[nodiscard]] auto read_u32_le(std::span<const std::byte> bytes, std::size_t offset) noexcept
    -> std::uint32_t {
    const auto b0 = std::to_integer<std::uint32_t>(bytes[offset]);
    const auto b1 = std::to_integer<std::uint32_t>(bytes[offset + 1]);
    const auto b2 = std::to_integer<std::uint32_t>(bytes[offset + 2]);
    const auto b3 = std::to_integer<std::uint32_t>(bytes[offset + 3]);

    return b0 | (b1 << 8U) | (b2 << 16U) | (b3 << 24U);
}

[[nodiscard]] auto has_magic(std::span<const std::byte> file) noexcept -> bool {
    constexpr char magic[] = "PS-X EXE";
    for (std::size_t i = 0; i < sizeof(magic) - 1; ++i) {
        if (std::to_integer<unsigned char>(file[i]) !=
            static_cast<unsigned char>(magic[i])) {
            return false;
        }
    }
    return true;
}

} // namespace

auto parse_psx_exe(std::span<const std::byte> file) noexcept -> PsxExeParseResult {
    if (file.size() < psx_exe_header_size) {
        return {PsxExeError::file_too_small, {}};
    }

    if (!has_magic(file)) {
        return {PsxExeError::invalid_magic, {}};
    }

    PsxExeHeader header{};
    header.entry_point = read_u32_le(file, 0x10);
    header.global_pointer = read_u32_le(file, 0x14);
    header.load_address = read_u32_le(file, 0x18);
    header.load_size = read_u32_le(file, 0x1C);
    header.reserved_address = read_u32_le(file, 0x20);
    header.reserved_size = read_u32_le(file, 0x24);
    header.bss_address = read_u32_le(file, 0x28);
    header.bss_size = read_u32_le(file, 0x2C);
    header.stack_address = read_u32_le(file, 0x30);
    header.stack_offset = read_u32_le(file, 0x34);

    const auto payload = file.subspan(psx_exe_header_size);
    if (header.load_size > payload.size()) {
        return {PsxExeError::payload_too_small, {}};
    }

    constexpr std::uint64_t address_space_size =
        static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max()) + 1U;
    const auto load_end = static_cast<std::uint64_t>(header.load_address) +
                          static_cast<std::uint64_t>(header.load_size);
    if (load_end > address_space_size) {
        return {PsxExeError::load_range_overflow, {}};
    }

    return {PsxExeError::none, {header, payload.first(header.load_size)}};
}

} // namespace nemesis
