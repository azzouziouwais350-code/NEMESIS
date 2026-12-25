#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <new>
#include <vector>

namespace nemesis::disc {

enum class Iso9660Error : std::uint8_t {
    none,
    invalid_sector_size,
    invalid_descriptor,
    invalid_directory_record,
    inconsistent_both_endian_value,
    invalid_root_directory,
    invalid_directory_data,
    directory_entry_not_found,
    invalid_file_record,
    output_buffer_too_small,
    unsupported_multi_extent,
    unsupported_interleaving,
    sector_read_failed,
    volume_descriptor_read_failed,
    primary_volume_descriptor_not_found,
    boot_entry_not_found,
    invalid_boot_config,
    boot_path_too_long,
    invalid_iso_path,
    path_component_not_directory,
};

struct Iso9660DirectoryRecord final {
    std::uint32_t extent_lba{};
    std::uint32_t data_length{};
    std::uint16_t volume_sequence_number{};
    std::uint8_t flags{};
    std::uint8_t file_unit_size{};
    std::uint8_t interleave_gap_size{};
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
    const auto identifier_end = 33U + identifier_length;
    const auto padding_length = (identifier_length & 1U) == 0U ? 1U : 0U;
    if (identifier_length == 0U ||
        identifier_end + padding_length > length)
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
    parsed.file_unit_size = record[26U];
    parsed.interleave_gap_size = record[27U];
    parsed.identifier_length = static_cast<std::uint8_t>(identifier_length);
    for (std::size_t i = 0U; i < identifier_length; ++i)
        parsed.identifier[i] = record[33U + i];
    output = parsed;
    return Iso9660Error::none;
}

// Finds an ASCII case-insensitive ISO 9660 identifier in raw directory data.
// Zero-length
// bytes terminate records until the next 2048-byte logical-block boundary.
// Directory records are required to remain within one logical block.
[[nodiscard]] constexpr auto find_iso9660_directory_entry(
    std::span<const std::uint8_t> directory_data,
    std::span<const std::uint8_t> identifier,
    Iso9660DirectoryRecord& output) noexcept -> Iso9660Error {
    if (identifier.empty()) return Iso9660Error::invalid_directory_data;
    std::size_t offset = 0U;
    while (offset < directory_data.size()) {
        if (directory_data[offset] == 0U) {
            const auto block_remaining = 2048U - (offset % 2048U);
            const auto remaining = directory_data.size() - offset;
            offset += block_remaining < remaining
                ? block_remaining : remaining;
            continue;
        }
        const auto record_length =
            static_cast<std::size_t>(directory_data[offset]);
        const auto block_offset = offset % 2048U;
        if (record_length < 34U ||
            record_length > directory_data.size() - offset ||
            record_length > 2048U - block_offset)
            return Iso9660Error::invalid_directory_data;
        Iso9660DirectoryRecord record{};
        const auto error = parse_iso9660_directory_record(
            directory_data.subspan(offset, record_length), record);
        if (error != Iso9660Error::none)
            return Iso9660Error::invalid_directory_data;
        if (record.identifier_length == identifier.size()) {
            const auto ascii_upper = [](std::uint8_t value) constexpr {
                return value >= static_cast<std::uint8_t>('a') &&
                       value <= static_cast<std::uint8_t>('z')
                    ? static_cast<std::uint8_t>(
                        value - static_cast<std::uint8_t>('a') +
                        static_cast<std::uint8_t>('A'))
                    : value;
            };
            bool equal = true;
            for (std::size_t i = 0U; i < identifier.size(); ++i)
                if (ascii_upper(record.identifier[i]) !=
                    ascii_upper(identifier[i])) {
                    equal = false;
                    break;
                }
            if (equal) {
                output = record;
                return Iso9660Error::none;
            }
        }
        offset += record_length;
    }
    return Iso9660Error::directory_entry_not_found;
}

// Reads one contiguous file or directory extent through a caller-supplied
// 2048-byte user-data sector reader. Multi-extent records are rejected.
template <typename ReadSector>
[[nodiscard]] auto read_iso9660_extent(
    const Iso9660PrimaryVolumeDescriptor& volume,
    const Iso9660DirectoryRecord& entry,
    std::span<std::uint8_t> output,
    bool expect_directory,
    ReadSector&& read_sector) -> Iso9660Error {
    const bool is_directory = (entry.flags & 0x02U) != 0U;
    if (is_directory != expect_directory ||
        entry.volume_sequence_number != volume.volume_sequence_number)
        return Iso9660Error::invalid_file_record;
    if ((entry.flags & 0x80U) != 0U)
        return Iso9660Error::unsupported_multi_extent;
    // Interleaved files place successive file units across non-contiguous
    // extents. The current reader only supports contiguous sector ranges.
    if (entry.file_unit_size != 0U || entry.interleave_gap_size != 0U)
        return Iso9660Error::unsupported_interleaving;
    if (entry.data_length == 0U) return Iso9660Error::none;
    if (output.size() < entry.data_length)
        return Iso9660Error::output_buffer_too_small;
    const auto sector_count =
        (static_cast<std::uint64_t>(entry.data_length) + 2047U) / 2048U;
    if (entry.extent_lba >= volume.volume_space_size ||
        sector_count > volume.volume_space_size - entry.extent_lba)
        return Iso9660Error::invalid_file_record;

    // Stage the complete extent so a later-sector I/O failure cannot leave
    // the caller's destination partially updated.
    std::vector<std::uint8_t> staged;
    try {
        staged.resize(entry.data_length);
    } catch (const std::bad_alloc&) {
        return Iso9660Error::output_buffer_too_small;
    }
    std::array<std::uint8_t, 2048U> sector{};
    std::size_t copied = 0U;
    for (std::uint64_t index = 0U; index < sector_count; ++index) {
        if (!read_sector(
                entry.extent_lba + static_cast<std::uint32_t>(index),
                std::span<std::uint8_t, 2048U>(sector)))
            return Iso9660Error::sector_read_failed;
        const auto remaining =
            static_cast<std::size_t>(entry.data_length) - copied;
        const auto amount = std::min(remaining, sector.size());
        std::copy_n(sector.begin(), amount, staged.begin() +
                    static_cast<std::ptrdiff_t>(copied));
        copied += amount;
    }
    std::copy(staged.begin(), staged.end(), output.begin());
    return Iso9660Error::none;
}

template <typename ReadSector>
[[nodiscard]] auto read_iso9660_file(
    const Iso9660PrimaryVolumeDescriptor& volume,
    const Iso9660DirectoryRecord& file,
    std::span<std::uint8_t> output,
    ReadSector&& read_sector) -> Iso9660Error {
    return read_iso9660_extent(
        volume, file, output, false, read_sector);
}

template <typename ReadSector>
[[nodiscard]] auto read_iso9660_directory(
    const Iso9660PrimaryVolumeDescriptor& volume,
    const Iso9660DirectoryRecord& directory,
    std::span<std::uint8_t> output,
    ReadSector&& read_sector) -> Iso9660Error {
    return read_iso9660_extent(
        volume, directory, output, true, read_sector);
}

 
// Searches a directory extent one logical block at a time. This avoids
// allocating the complete directory merely to locate a single entry and
// supports root directories larger than the caller's sector scratch buffer.
template <typename ReadSector>
[[nodiscard]] auto find_iso9660_directory_entry_in_extent(
    const Iso9660PrimaryVolumeDescriptor& volume,
    const Iso9660DirectoryRecord& directory,
    std::span<const std::uint8_t> identifier,
    ReadSector&& read_sector,
    Iso9660DirectoryRecord& output) -> Iso9660Error {
    if ((directory.flags & 0x02U) == 0U ||
        directory.volume_sequence_number != volume.volume_sequence_number ||
        directory.data_length == 0U)
        return Iso9660Error::invalid_file_record;
    if ((directory.flags & 0x80U) != 0U)
        return Iso9660Error::unsupported_multi_extent;
    if (directory.file_unit_size != 0U ||
        directory.interleave_gap_size != 0U)
        return Iso9660Error::unsupported_interleaving;
    const auto sector_count =
        (static_cast<std::uint64_t>(directory.data_length) + 2047U) / 2048U;
    if (directory.extent_lba >= volume.volume_space_size ||
        sector_count > volume.volume_space_size - directory.extent_lba)
        return Iso9660Error::invalid_file_record;

    std::array<std::uint8_t, 2048U> sector{};
    for (std::uint64_t index = 0U; index < sector_count; ++index) {
        if (!read_sector(
                directory.extent_lba + static_cast<std::uint32_t>(index),
                std::span<std::uint8_t, 2048U>(sector)))
            return Iso9660Error::sector_read_failed;
        const auto remaining =
            static_cast<std::size_t>(directory.data_length) -
            static_cast<std::size_t>(index * 2048U);
        const auto bytes_in_block = std::min(remaining, sector.size());
        Iso9660DirectoryRecord candidate{};
        const auto error = find_iso9660_directory_entry(
            std::span<const std::uint8_t>(sector).first(bytes_in_block),
            identifier, candidate);
        if (error == Iso9660Error::none) {
            output = candidate;
            return Iso9660Error::none;
        }
        if (error != Iso9660Error::directory_entry_not_found)
            return error;
    }
    return Iso9660Error::directory_entry_not_found;
}

// Parses the ISO 9660 Primary Volume Descriptor (type 1, identifier CD001,
// version 1) from a 2048-byte user-data sector. The current reader supports
// bounded single-extent files, exact directory identifiers and slash-separated
// path traversal. Joliet, supplementary descriptors and multi-extent files are
// intentionally unsupported.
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


struct Iso9660BootConfig final {
    std::array<char, 256U> boot_path{};
    std::uint16_t boot_path_length{};
};

[[nodiscard]] constexpr auto iso_ascii_lower(char value) noexcept -> char {
    return value >= 'A' && value <= 'Z'
        ? static_cast<char>(value - 'A' + 'a') : value;
}

[[nodiscard]] constexpr auto iso_ascii_upper(std::uint8_t value) noexcept
    -> std::uint8_t {
    return value >= static_cast<std::uint8_t>('a') &&
           value <= static_cast<std::uint8_t>('z')
        ? static_cast<std::uint8_t>(value - static_cast<std::uint8_t>('a') +
                                    static_cast<std::uint8_t>('A'))
        : value;
}

// Extracts the BOOT=cdrom:\... entry from a user-data SYSTEM.CNF file.
// The returned path is relative to the ISO root and uses '/' separators.
[[nodiscard]] constexpr auto parse_iso9660_system_cnf(
    std::span<const std::uint8_t> contents,
    Iso9660BootConfig& output) noexcept -> Iso9660Error {
    std::size_t line_start = 0U;
    while (line_start < contents.size()) {
        auto line_end = line_start;
        while (line_end < contents.size() && contents[line_end] != '\r' &&
               contents[line_end] != '\n')
            ++line_end;
        auto first = line_start;
        while (first < line_end &&
               (contents[first] == ' ' || contents[first] == '\t'))
            ++first;
        auto equals = first;
        while (equals < line_end && contents[equals] != '=')
            ++equals;
        if (equals < line_end) {
            auto key_end = equals;
            while (key_end > first &&
                   (contents[key_end - 1U] == ' ' ||
                    contents[key_end - 1U] == '\t'))
                --key_end;
            const bool is_boot_key = key_end - first == 4U &&
                iso_ascii_lower(static_cast<char>(contents[first])) == 'b' &&
                iso_ascii_lower(static_cast<char>(contents[first + 1U])) == 'o' &&
                iso_ascii_lower(static_cast<char>(contents[first + 2U])) == 'o' &&
                iso_ascii_lower(static_cast<char>(contents[first + 3U])) == 't';
            if (is_boot_key) {
                auto value_start = equals + 1U;
                while (value_start < line_end &&
                       (contents[value_start] == ' ' ||
                        contents[value_start] == '\t'))
                    ++value_start;
                auto value_end = line_end;
                while (value_end > value_start &&
                       (contents[value_end - 1U] == ' ' ||
                        contents[value_end - 1U] == '\t'))
                    --value_end;
                constexpr char prefix[] = "cdrom:";
                if (value_end - value_start < 7U)
                    return Iso9660Error::invalid_boot_config;
                for (std::size_t i = 0U; i < 6U; ++i)
                    if (iso_ascii_lower(static_cast<char>(
                            contents[value_start + i])) != prefix[i])
                        return Iso9660Error::invalid_boot_config;
                if (contents[value_start + 6U] != '/' &&
                    contents[value_start + 6U] != '\\')
                    return Iso9660Error::invalid_boot_config;
                value_start += 7U;
                while (value_start < value_end &&
                       (contents[value_start] == '/' ||
                        contents[value_start] == '\\'))
                    ++value_start;
                const auto path_length = value_end - value_start;
                if (path_length == 0U)
                    return Iso9660Error::invalid_boot_config;
                if (path_length > 255U)
                    return Iso9660Error::boot_path_too_long;
                Iso9660BootConfig parsed{};
                for (std::size_t i = 0U; i < path_length; ++i) {
                    const auto ch = contents[value_start + i];
                    if (ch < 0x20U || ch > 0x7EU)
                        return Iso9660Error::invalid_boot_config;
                    parsed.boot_path[i] = ch == '\\'
                        ? '/' : static_cast<char>(ch);
                }
                parsed.boot_path_length =
                    static_cast<std::uint16_t>(path_length);
                output = parsed;
                return Iso9660Error::none;
            }
        }
        line_start = line_end;
        while (line_start < contents.size() &&
               (contents[line_start] == '\r' ||
                contents[line_start] == '\n'))
            ++line_start;
    }
    return Iso9660Error::boot_entry_not_found;
}

// Resolves a slash-separated ISO 9660 path starting at the PVD root.
// Each directory level is searched sector-wise; the scratch argument remains
// for source compatibility with existing callers.
template <typename ReadSector>
[[nodiscard]] auto resolve_iso9660_path(
    const Iso9660PrimaryVolumeDescriptor& volume,
    std::span<const char> path,
    std::span<std::uint8_t> directory_scratch,
    ReadSector&& read_sector,
    Iso9660DirectoryRecord& output) -> Iso9660Error {
    if (path.empty() || path.front() == '/' || path.back() == '/')
        return Iso9660Error::invalid_iso_path;
    auto current_directory = volume.root_directory;
    std::size_t component_start = 0U;
    while (component_start < path.size()) {
        auto component_end = component_start;
        while (component_end < path.size() && path[component_end] != '/')
            ++component_end;
        const auto component_length = component_end - component_start;
        if (component_length == 0U)
            return Iso9660Error::invalid_iso_path;
        for (std::size_t i = component_start; i < component_end; ++i)
            if (path[i] == '\\' || path[i] < 0x21 || path[i] > 0x7E)
                return Iso9660Error::invalid_iso_path;

        // Search the directory extent one logical block at a time. The
        // legacy scratch parameter remains in the API for source compatibility,
        // but path traversal no longer needs a caller-sized directory buffer.
        (void)directory_scratch;
        if (component_length > 255U)
            return Iso9660Error::invalid_iso_path;
        std::array<std::uint8_t, 255U> normalized_component{};
        for (std::size_t i = 0U; i < component_length; ++i) {
            normalized_component[i] = iso_ascii_upper(
                static_cast<std::uint8_t>(path[component_start + i]));
        }
        const auto component_bytes = std::span<const std::uint8_t>(
            normalized_component.data(), component_length);
        Iso9660DirectoryRecord found{};
        auto find_error = find_iso9660_directory_entry_in_extent(
            volume, current_directory, component_bytes, read_sector, found);
        // ISO 9660 identifiers normally carry a ;1 version suffix. Some
        // SYSTEM.CNF BOOT paths may omit it on files or directories, so
        // retry the conventional version for any component without one.
        if (find_error == Iso9660Error::directory_entry_not_found &&
            std::find(path.begin() + static_cast<std::ptrdiff_t>(component_start),
                      path.begin() + static_cast<std::ptrdiff_t>(component_end),
                      ';') ==
                path.begin() + static_cast<std::ptrdiff_t>(component_end)) {
            constexpr std::size_t version_suffix_size = 2U;
            std::array<std::uint8_t, 257U> versioned_component{};
            if (component_length + version_suffix_size <=
                versioned_component.size()) {
                std::copy(component_bytes.begin(), component_bytes.end(),
                          versioned_component.begin());
                versioned_component[component_length] = ';';
                versioned_component[component_length + 1U] = '1';
                find_error = find_iso9660_directory_entry_in_extent(
                    volume, current_directory,
                    std::span<const std::uint8_t>(
                        versioned_component.data(),
                        component_length + version_suffix_size),
                    read_sector, found);
            }
        }
        if (find_error != Iso9660Error::none) return find_error;

        const bool last_component = component_end == path.size();
        const bool is_directory = (found.flags & 0x02U) != 0U;
        if (last_component) {
            if (is_directory) return Iso9660Error::invalid_file_record;
            output = found;
            return Iso9660Error::none;
        }
        if (!is_directory)
            return Iso9660Error::path_component_not_directory;
        current_directory = found;
        component_start = component_end + 1U;
    }
    return Iso9660Error::invalid_iso_path;
}

template <typename ReadSector>
[[nodiscard]] auto read_iso9660_primary_volume_descriptor(
    ReadSector&& read_sector,
    Iso9660PrimaryVolumeDescriptor& output) -> Iso9660Error {
    std::array<std::uint8_t, 2048U> sector{};
    // ISO 9660 volume descriptor sets begin at LBA 16. Bound the scan so
    // malformed media cannot cause an unbounded boot-time search.
    for (std::uint32_t lba = 16U; lba < 272U; ++lba) {
        if (!read_sector(lba, std::span<std::uint8_t, 2048U>(sector)))
            return Iso9660Error::volume_descriptor_read_failed;
        if (sector[1U] != 'C' || sector[2U] != 'D' ||
            sector[3U] != '0' || sector[4U] != '0' ||
            sector[5U] != '1' || sector[6U] != 1U)
            return Iso9660Error::invalid_descriptor;
        if (sector[0U] == 255U)
            return Iso9660Error::primary_volume_descriptor_not_found;
        if (sector[0U] == 1U) {
            Iso9660PrimaryVolumeDescriptor parsed{};
            const auto error =
                parse_iso9660_primary_volume_descriptor(sector, parsed);
            if (error != Iso9660Error::none) return error;
            output = parsed;
            return Iso9660Error::none;
        }
    }
    return Iso9660Error::primary_volume_descriptor_not_found;
}


struct Iso9660BootExecutableInfo final {
    Iso9660PrimaryVolumeDescriptor volume{};
    Iso9660DirectoryRecord system_cnf_file{};
    Iso9660DirectoryRecord executable_file{};
    std::uint32_t executable_size{};
};

// Disc-level boot discovery pipeline. The callback accepts ISO-relative LBAs
// and returns decoded 2048-byte user-data sectors. Caller-owned buffers bound
// directory, SYSTEM.CNF and executable memory use; output is published only
// after the complete file has been read successfully.
template <typename ReadSector>
[[nodiscard]] auto read_iso9660_boot_executable(
    ReadSector&& read_sector,
    std::span<std::uint8_t> directory_scratch,
    std::span<std::uint8_t> system_cnf_scratch,
    std::span<std::uint8_t> executable_output,
    Iso9660BootExecutableInfo& output) -> Iso9660Error {
    Iso9660PrimaryVolumeDescriptor volume{};
    const auto volume_error =
        read_iso9660_primary_volume_descriptor(read_sector, volume);
    if (volume_error != Iso9660Error::none) return volume_error;

    // Locate SYSTEM.CNF without materializing the entire root directory.
    // This keeps boot discovery bounded even when the root spans many sectors.
    constexpr std::array<std::uint8_t, 12U> system_cnf_versioned{
        'S','Y','S','T','E','M','.','C','N','F',';','1'};
    constexpr std::array<std::uint8_t, 10U> system_cnf_unversioned{
        'S','Y','S','T','E','M','.','C','N','F'};
    Iso9660DirectoryRecord system_cnf{};
    auto system_error = find_iso9660_directory_entry_in_extent(
        volume, volume.root_directory, system_cnf_versioned,
        read_sector, system_cnf);
    if (system_error == Iso9660Error::directory_entry_not_found) {
        system_error = find_iso9660_directory_entry_in_extent(
            volume, volume.root_directory, system_cnf_unversioned,
            read_sector, system_cnf);
    }
    if (system_error != Iso9660Error::none) return system_error;
    if (system_cnf.data_length > system_cnf_scratch.size())
        return Iso9660Error::output_buffer_too_small;

    const auto config_read_error = read_iso9660_file(
        volume, system_cnf,
        system_cnf_scratch.first(system_cnf.data_length), read_sector);
    if (config_read_error != Iso9660Error::none) return config_read_error;

    Iso9660BootConfig config{};
    const auto config_error = parse_iso9660_system_cnf(
        std::span<const std::uint8_t>(
            system_cnf_scratch.data(), system_cnf.data_length), config);
    if (config_error != Iso9660Error::none) return config_error;

    Iso9660DirectoryRecord executable{};
    const auto path_error = resolve_iso9660_path(
        volume,
        std::span<const char>(config.boot_path.data(),
                              config.boot_path_length),
        directory_scratch, read_sector, executable);
    if (path_error != Iso9660Error::none) return path_error;
    if (executable.data_length > executable_output.size())
        return Iso9660Error::output_buffer_too_small;

    const auto executable_read_error = read_iso9660_file(
        volume, executable,
        executable_output.first(executable.data_length), read_sector);
    if (executable_read_error != Iso9660Error::none)
        return executable_read_error;

    output = {volume, system_cnf, executable, executable.data_length};
    return Iso9660Error::none;
}

} // namespace nemesis::disc
