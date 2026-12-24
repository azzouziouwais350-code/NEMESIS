#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nemesis::disc {

enum class Iso9660Error : std::uint8_t {
    none,
    invalid_sector_size,
    invalid_descriptor,
    invalid_directory_record,
    inconsistent_both_endian_value,
    invalid_root_directory,
};

struct Iso9660DirectoryRecord final {
    std::uint32_t extent_lba{};
    std::uint32_t data_length{};
    std::uint16_t volume_sequence_number{};
    std::uint8_t flags{};
    std::array<std::uint8_t, 255U> identifier{};
    std::uint8_t identifier_length{};
};

struct Iso9660PrimaryVolumeDescriptor final {
    std::uint32_t volume_space_size{};
    std::uint16_t volume_set_size{};
    std::uint16_t volume_sequence_number{};
    std::uint16_t logical_block_size{};
    Iso9660DirectoryRecord root_directory{};
};

namespace detail {

[[nodiscard]] constexpr auto iso_le16(
    std::span<const std::uint8_t> bytes, std::size_t offset) noexcept
    -> std::uint16_t {
    return static_cast<std::uint16_t>(bytes[offset]) |
        static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(bytes[offset + 1U]) << 8U);
}

[[nodiscard]] constexpr auto iso_be16(
    std::span<const std::uint8_t> bytes, std::size_t offset) noexcept
    -> std::uint16_t {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes[offset]) << 8U) |
        static_cast<std::uint16_t>(bytes[offset + 1U]));
}

[[nodiscard]] constexpr auto iso_le32(
    std::span<const std::uint8_t> bytes, std::size_t offset) noexcept
    -> std::uint32_t {
    return static_cast<std::uint32_t>(bytes[offset]) |
        (static_cast<std::uint32_t>(bytes[offset + 1U]) << 8U) |
        (static_cast<std::uint32_t>(bytes[offset + 2U]) << 16U) |
        (static_cast<std::uint32_t>(bytes[offset + 3U]) << 24U);
}

[[nodiscard]] constexpr auto iso_be32(
    std::span<const std::uint8_t> bytes, std::size_t offset) noexcept
    -> std::uint32_t {
    return (static_cast<std::uint32_t>(bytes[offset]) << 24U) |
        (static_cast<std::uint32_t>(bytes[offset + 1U]) << 16U) |
        (static_cast<std::uint32_t>(bytes[offset + 2U]) << 8U) |
        static_cast<std::uint32_t>(bytes[offset + 3U]);
}

} // namespace detail

// Parses one ISO 9660 directory record and copies its identifier into the
// bounded result record, so the result does not depend on sector-buffer lifetime.
[[nodiscard]] constexpr auto parse_iso9660_directory_record(
    std::span<const std::uint8_t> bytes,
    Iso9660DirectoryRecord& output) noexcept -> Iso9660Error {
    if (bytes.empty()) return Iso9660Error::invalid_directory_record;
    const auto length = static_cast<std::size_t>(bytes[0U]);
    if (length < 34U || length > bytes.size())
        return Iso9660Error::invalid_directory_record;
    const auto record = bytes.first(length);
    const auto identifier_length = static_cast<std::size_t>(record[32U]);
    if (identifier_length == 0U || 33U + identifier_length > length)
        return Iso9660Error::invalid_directory_record;
    const auto extent_le = detail::iso_le32(record, 2U);
    const auto extent_be = detail::iso_be32(record, 6U);
    const auto size_le = detail::iso_le32(record, 10U);
    const auto size_be = detail::iso_be32(record, 14U);
    const auto sequence_le = detail::iso_le16(record, 28U);
    const auto sequence_be = detail::iso_be16(record, 30U);
    if (extent_le != extent_be || size_le != size_be ||
        sequence_le != sequence_be)
        return Iso9660Error::inconsistent_both_endian_value;
    Iso9660DirectoryRecord parsed{};
    parsed.extent_lba = extent_le;
    parsed.data_length = size_le;
    parsed.volume_sequence_number = sequence_le;
    parsed.flags = record[25U];
    parsed.identifier_length = static_cast<std::uint8_t>(identifier_length);
    for (std::size_t i = 0U; i < identifier_length; ++i)
        parsed.identifier[i] = record[33U + i];
    output = parsed;
    return Iso9660Error::none;
}

// Parses the ISO 9660 Primary Volume Descriptor (type 1, identifier CD001,
// version 1) from a 2048-byte user-data sector. Multi-extent files, Joliet,
// supplementary descriptors and directory traversal are intentionally
// outside this first parser boundary.
[[nodiscard]] constexpr auto parse_iso9660_primary_volume_descriptor(
    std::span<const std::uint8_t> sector,
    Iso9660PrimaryVolumeDescriptor& output) noexcept -> Iso9660Error {
    if (sector.size() != 2048U) return Iso9660Error::invalid_sector_size;
    if (sector[0U] != 1U || sector[1U] != 'C' || sector[2U] != 'D' ||
        sector[3U] != '0' || sector[4U] != '0' || sector[5U] != '1' ||
        sector[6U] != 1U)
        return Iso9660Error::invalid_descriptor;

    const auto volume_space_le = detail::iso_le32(sector, 80U);
    const auto volume_space_be = detail::iso_be32(sector, 84U);
    const auto volume_set_le = detail::iso_le16(sector, 120U);
    const auto volume_set_be = detail::iso_be16(sector, 122U);
    const auto volume_sequence_le = detail::iso_le16(sector, 124U);
    const auto volume_sequence_be = detail::iso_be16(sector, 126U);
    const auto block_size_le = detail::iso_le16(sector, 128U);
    const auto block_size_be = detail::iso_be16(sector, 130U);
    if (volume_space_le != volume_space_be ||
        volume_set_le != volume_set_be ||
        volume_sequence_le != volume_sequence_be ||
        block_size_le != block_size_be)
        return Iso9660Error::inconsistent_both_endian_value;
    if (block_size_le != 2048U || volume_space_le == 0U ||
        volume_set_le == 0U || volume_sequence_le == 0U ||
        volume_sequence_le > volume_set_le)
        return Iso9660Error::invalid_descriptor;

    Iso9660DirectoryRecord root{};
    const auto root_error = parse_iso9660_directory_record(
        sector.subspan(156U, 34U), root);
    const auto root_sector_count =
        (static_cast<std::uint64_t>(root.data_length) + block_size_le - 1U) /
        block_size_le;
    if (root_error != Iso9660Error::none ||
        root.identifier_length != 1U || root.identifier[0U] != 0U ||
        (root.flags & 0x02U) == 0U || root.data_length == 0U ||
        root.volume_sequence_number != volume_sequence_le ||
        root.extent_lba >= volume_space_le ||
        root_sector_count > volume_space_le - root.extent_lba)
        return Iso9660Error::invalid_root_directory;

    output = {
        volume_space_le, volume_set_le, volume_sequence_le,
        block_size_le, root};
    return Iso9660Error::none;
}

} // namespace nemesis::disc
