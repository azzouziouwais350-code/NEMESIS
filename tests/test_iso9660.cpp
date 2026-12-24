#include <nemesis/disc/iso9660.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <span>

namespace {
auto put_le16(std::span<std::uint8_t> out, std::size_t at,
              std::uint16_t value) -> void {
    out[at] = static_cast<std::uint8_t>(value);
    out[at + 1U] = static_cast<std::uint8_t>(value >> 8U);
}
auto put_be16(std::span<std::uint8_t> out, std::size_t at,
              std::uint16_t value) -> void {
    out[at] = static_cast<std::uint8_t>(value >> 8U);
    out[at + 1U] = static_cast<std::uint8_t>(value);
}
auto put_le32(std::span<std::uint8_t> out, std::size_t at,
              std::uint32_t value) -> void {
    for (unsigned i = 0U; i < 4U; ++i)
        out[at + i] = static_cast<std::uint8_t>(value >> (i * 8U));
}
auto put_be32(std::span<std::uint8_t> out, std::size_t at,
              std::uint32_t value) -> void {
    for (unsigned i = 0U; i < 4U; ++i)
        out[at + i] = static_cast<std::uint8_t>(value >> ((3U - i) * 8U));
}
auto put_both16(std::span<std::uint8_t> out, std::size_t at,
                std::uint16_t value) -> void {
    put_le16(out, at, value);
    put_be16(out, at + 2U, value);
}
auto put_both32(std::span<std::uint8_t> out, std::size_t at,
                std::uint32_t value) -> void {
    put_le32(out, at, value);
    put_be32(out, at + 4U, value);
}
auto make_directory_record(std::span<std::uint8_t> out,
                            std::uint32_t extent, std::uint32_t size,
                            std::uint8_t flags, std::uint8_t identifier) -> void {
    out[0U] = 34U;
    put_both32(out, 2U, extent);
    put_both32(out, 10U, size);
    out[25U] = flags;
    put_both16(out, 28U, 1U);
    out[32U] = 1U;
    out[33U] = identifier;
}

auto make_directory_record_name(std::span<std::uint8_t> out,
                                std::uint32_t extent, std::uint32_t size,
                                std::uint8_t flags,
                                std::span<const std::uint8_t> identifier) -> void {
    const auto padding = (identifier.size() & 1U) == 0U ? 1U : 0U;
    const auto length = 33U + identifier.size() + padding;
    out[0U] = static_cast<std::uint8_t>(length);
    put_both32(out, 2U, extent);
    put_both32(out, 10U, size);
    out[25U] = flags;
    put_both16(out, 28U, 1U);
    out[32U] = static_cast<std::uint8_t>(identifier.size());
    for (std::size_t i = 0U; i < identifier.size(); ++i)
        out[33U + i] = identifier[i];
}
} // namespace

auto test_iso9660() -> bool {
    const auto fail = [](int stage) noexcept { std::fprintf(stderr, "[ISO9660] stage %d failed\n", stage); return false; };
    using namespace nemesis::disc;
    std::array<std::uint8_t, 2048U> sector{};
    sector[0U] = 1U;
    sector[1U] = 'C'; sector[2U] = 'D'; sector[3U] = '0';
    sector[4U] = '0'; sector[5U] = '1'; sector[6U] = 1U;
    put_both32(sector, 80U, 1200U);
    put_both16(sector, 120U, 1U);
    put_both16(sector, 124U, 1U);
    put_both16(sector, 128U, 2048U);
    make_directory_record(std::span<std::uint8_t>(sector).subspan(156U, 34U),
                          20U, 2048U, 0x02U, 0U);

    Iso9660PrimaryVolumeDescriptor descriptor{};
    if (parse_iso9660_primary_volume_descriptor(sector, descriptor) !=
            Iso9660Error::none ||
        descriptor.volume_space_size != 1200U ||
        descriptor.logical_block_size != 2048U ||
        descriptor.root_directory.extent_lba != 20U ||
        descriptor.root_directory.data_length != 2048U ||
        descriptor.root_directory.identifier_length != 1U)
        return fail(2);

    auto malformed = sector;
    malformed[1U] = 'X';
    if (parse_iso9660_primary_volume_descriptor(malformed, descriptor) !=
        Iso9660Error::invalid_descriptor)
        return fail(3);

    malformed = sector;
    malformed[84U] ^= 1U;
    if (parse_iso9660_primary_volume_descriptor(malformed, descriptor) !=
        Iso9660Error::inconsistent_both_endian_value)
        return fail(4);

    malformed = sector;
    malformed[156U + 25U] = 0U;
    if (parse_iso9660_primary_volume_descriptor(malformed, descriptor) !=
        Iso9660Error::invalid_root_directory)
        return fail(5);

    malformed = sector;
    make_directory_record(std::span<std::uint8_t>(malformed).subspan(156U, 34U),
                          1199U, 4096U, 0x02U, 0U);
    if (parse_iso9660_primary_volume_descriptor(malformed, descriptor) !=
        Iso9660Error::invalid_root_directory)
        return fail(7);

    std::array<std::uint8_t, 34U> record{};
    make_directory_record(record, 77U, 4096U, 0U, 'A');
    Iso9660DirectoryRecord parsed{};
    if (parse_iso9660_directory_record(record, parsed) != Iso9660Error::none ||
        parsed.extent_lba != 77U || parsed.data_length != 4096U ||
        parsed.identifier_length != 1U || parsed.identifier[0U] != 'A')
        return fail(6);

    std::array<std::uint8_t, 4096U> directory{};
    constexpr std::array<std::uint8_t, 12U> system_cnf{
        'S','Y','S','T','E','M','.','C','N','F',';','1'};
    make_directory_record_name(
        std::span<std::uint8_t>(directory).subspan(2048U, 48U),
        90U, 128U, 0U, system_cnf);
    Iso9660DirectoryRecord found{};
    if (find_iso9660_directory_entry(directory, system_cnf, found) !=
            Iso9660Error::none ||
        found.extent_lba != 90U || found.data_length != 128U ||
        found.identifier_length != system_cnf.size())
        return fail(8);

    constexpr std::array<std::uint8_t, 8U> missing_name{
        'M','I','S','S','I','N','G',';'};
    if (find_iso9660_directory_entry(directory, missing_name, found) !=
        Iso9660Error::directory_entry_not_found)
        return fail(9);

    std::array<std::uint8_t, 4096U> crossing{};
    make_directory_record_name(
        std::span<std::uint8_t>(crossing).subspan(2040U, 48U),
        90U, 128U, 0U, system_cnf);
    if (find_iso9660_directory_entry(crossing, system_cnf, found) !=
        Iso9660Error::invalid_directory_data)
        return fail(10);

    record[14U] ^= 0x80U;
    if (parse_iso9660_directory_record(record, parsed) !=
        Iso9660Error::inconsistent_both_endian_value) return fail(99);
    return true;
}
