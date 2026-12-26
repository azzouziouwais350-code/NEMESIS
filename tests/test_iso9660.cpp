#include <nemesis/disc/iso9660.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string_view>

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


    std::uint32_t descriptor_reads = 0U;
    const auto descriptor_reader = [&](
        std::uint32_t lba, std::span<std::uint8_t, 2048U> bytes) {
        ++descriptor_reads;
        std::fill(bytes.begin(), bytes.end(), 0U);
        bytes[1U] = 'C'; bytes[2U] = 'D'; bytes[3U] = '0';
        bytes[4U] = '0'; bytes[5U] = '1'; bytes[6U] = 1U;
        if (lba == 16U) {
            bytes[0U] = 0U; // Boot record: skip until a PVD appears.
            return true;
        }
        if (lba == 17U) {
            bytes[0U] = 2U; // Supplementary descriptor: skip until the PVD.
            return true;
        }
        if (lba == 18U) {
            std::copy(sector.begin(), sector.end(), bytes.begin());
            return true;
        }
        if (lba == 19U) {
            bytes[0U] = 255U;
            return true;
        }
        return false;
    };
    Iso9660PrimaryVolumeDescriptor scanned{};
    if (read_iso9660_primary_volume_descriptor(
            descriptor_reader, scanned) != Iso9660Error::none ||
        descriptor_reads != 3U || scanned.root_directory.extent_lba != 20U)
        return fail(15);

    const auto no_pvd_reader = [](
        std::uint32_t, std::span<std::uint8_t, 2048U> bytes) {
        std::fill(bytes.begin(), bytes.end(), 0U);
        bytes[0U] = 255U;
        bytes[1U] = 'C'; bytes[2U] = 'D'; bytes[3U] = '0';
        bytes[4U] = '0'; bytes[5U] = '1'; bytes[6U] = 1U;
        return true;
    };

    // A transport failure partway through descriptor discovery must not
    // publish a partially discovered volume over the caller's prior result.
    auto descriptor_failure_reader = [](
        std::uint32_t lba, std::span<std::uint8_t, 2048U> bytes) {
        if (lba == 17U) return false;
        std::fill(bytes.begin(), bytes.end(), 0U);
        bytes[1U] = 'C'; bytes[2U] = 'D'; bytes[3U] = '0';
        bytes[4U] = '0'; bytes[5U] = '1'; bytes[6U] = 1U;
        bytes[0U] = lba == 16U ? 0U : 255U;
        return true;
    };
    scanned.volume_space_size = 0xA5A5A5A5U;
    scanned.root_directory.extent_lba = 0x5A5A5A5AU;
    if (read_iso9660_primary_volume_descriptor(
            descriptor_failure_reader, scanned) !=
            Iso9660Error::volume_descriptor_read_failed ||
        scanned.volume_space_size != 0xA5A5A5A5U ||
        scanned.root_directory.extent_lba != 0x5A5A5A5AU)
        return fail(33);

    if (read_iso9660_primary_volume_descriptor(
            no_pvd_reader, scanned) !=
        Iso9660Error::primary_volume_descriptor_not_found)
        return fail(16);


    constexpr char boot_config_text[] =
        "TCB = 4\r\nBOOT = cdrom:\\SLUS_005.06;1\r\n";
    const auto boot_bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(boot_config_text),
        sizeof(boot_config_text) - 1U);
    Iso9660BootConfig boot_config{};
    const auto boot_error = parse_iso9660_system_cnf(boot_bytes, boot_config);
    if (boot_error != Iso9660Error::none ||
        boot_config.boot_path_length != 13U ||
        std::string_view(boot_config.boot_path.data(),
                         boot_config.boot_path_length) != "SLUS_005.06;1") {
        std::fprintf(stderr, "[ISO9660] boot error=%u length=%u path='%.*s'\n",
            static_cast<unsigned>(boot_error),
            static_cast<unsigned>(boot_config.boot_path_length),
            static_cast<int>(boot_config.boot_path_length),
            boot_config.boot_path.data());
        return fail(17);
    }

    std::array<std::uint8_t, 300U> oversized_boot_config{};
    oversized_boot_config.fill(static_cast<std::uint8_t>('A'));
    constexpr char oversized_boot_prefix[] = "BOOT = cdrom:\\";
    for (std::size_t i = 0U; i < sizeof(oversized_boot_prefix) - 1U; ++i)
        oversized_boot_config[i] = static_cast<std::uint8_t>(
            oversized_boot_prefix[i]);
    boot_config.boot_path.fill('\0');
    boot_config.boot_path[0U] = 'Z';
    boot_config.boot_path_length = 7U;
    if (parse_iso9660_system_cnf(oversized_boot_config, boot_config) !=
            Iso9660Error::boot_path_too_long ||
        boot_config.boot_path_length != 7U ||
        boot_config.boot_path[0U] != 'Z')
        return fail(19);

    constexpr char nested_boot_text[] = "boot = CDROM:/DIR/GAME.EXE;1\n";
    const auto nested_boot_bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(nested_boot_text),
        sizeof(nested_boot_text) - 1U);
    if (parse_iso9660_system_cnf(nested_boot_bytes, boot_config) !=
            Iso9660Error::none ||
        std::string_view(boot_config.boot_path.data(),
                         boot_config.boot_path_length) != "DIR/GAME.EXE;1")
        return fail(18);
    const auto nested_boot_config = boot_config;

    // A malformed BOOT assignment must not partially replace a previously
    // parsed configuration. The separator after cdrom: is mandatory.
    constexpr char malformed_boot_text[] =
        "BOOT = cdrom:GAME.EXE;1\\r\\n";
    const auto malformed_boot_bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(malformed_boot_text),
        sizeof(malformed_boot_text) - 1U);
    if (parse_iso9660_system_cnf(malformed_boot_bytes, boot_config) !=
            Iso9660Error::invalid_boot_config ||
        boot_config.boot_path_length != nested_boot_config.boot_path_length ||
        std::string_view(boot_config.boot_path.data(),
                         boot_config.boot_path_length) != "DIR/GAME.EXE;1")
        return fail(751);

    // Accept common SYSTEM.CNF formatting variations: tabs around the
    // assignment, mixed-case tokens, CR-only separators and no final newline.
    constexpr char compact_boot_text[] =
        "\t bOoT\t=\tCdRoM:\\GAME.EXE;1\rTCB = 4";
    const auto compact_boot_bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(compact_boot_text),
        sizeof(compact_boot_text) - 1U);
    if (parse_iso9660_system_cnf(compact_boot_bytes, boot_config) !=
            Iso9660Error::none ||
        std::string_view(boot_config.boot_path.data(),
                         boot_config.boot_path_length) != "GAME.EXE;1")
        return fail(750);
    boot_config = nested_boot_config;

    constexpr std::array<std::uint8_t, 5U> dir_name{'D','I','R',';','1'};
    constexpr std::array<std::uint8_t, 10U> game_name{
        'G','A','M','E','.','E','X','E',';','1'};
    std::array<std::uint8_t, 2048U> root_directory{};
    std::array<std::uint8_t, 4096U> nested_directory{};
    make_directory_record_name(root_directory, 30U, 4096U, 0x02U, dir_name);
    constexpr std::array<std::uint8_t, 12U> system_cnf_name{
        'S','Y','S','T','E','M','.','C','N','F',';','1'};
    constexpr char system_cnf_contents[] =
        "BOOT = cdrom:\\DIR\\GAME.EXE;1\r\n";
    make_directory_record_name(
        std::span<std::uint8_t>(root_directory).subspan(38U, 48U),
        50U, sizeof(system_cnf_contents) - 1U, 0U, system_cnf_name);
    make_directory_record_name(
        std::span<std::uint8_t>(nested_directory).subspan(2048U),
        40U, 64U, 0U, game_name);
    const auto iso_sector_reader = [&](
        std::uint32_t lba, std::span<std::uint8_t, 2048U> bytes) {
        std::fill(bytes.begin(), bytes.end(), 0U);
        if (lba == 16U) {
            std::copy(sector.begin(), sector.end(), bytes.begin());
            return true;
        }
        if (lba == 20U) {
            std::copy(root_directory.begin(), root_directory.end(), bytes.begin());
            return true;
        }
        if (lba == 30U) {
            std::copy_n(nested_directory.begin(), 2048U, bytes.begin());
            return true;
        }
        if (lba == 31U) {
            std::copy_n(nested_directory.begin() + 2048U, 2048U, bytes.begin());
            return true;
        }
        if (lba == 40U) {
            std::fill(bytes.begin(), bytes.end(), 0xA5U);
            return true;
        }
        if (lba == 50U) {
            std::copy_n(
                reinterpret_cast<const std::uint8_t*>(system_cnf_contents),
                sizeof(system_cnf_contents) - 1U, bytes.begin());
            return true;
        }
        return false;
    };
    std::array<std::uint8_t, 2048U> directory_scratch{};
    const auto boot_path = std::span<const char>(
        boot_config.boot_path.data(), boot_config.boot_path_length);
    Iso9660DirectoryRecord boot_file{};
    if (resolve_iso9660_path(
            descriptor, boot_path, directory_scratch,
            iso_sector_reader, boot_file) != Iso9660Error::none ||
        boot_file.extent_lba != 40U || boot_file.data_length != 64U)
        return fail(21);

    // An explicitly requested ;1 directory version is accepted without
    // relying on the implicit fallback path.
    constexpr std::array<char, 14U> explicit_directory_version{
        'D','I','R',';','1','/','G','A','M','E','.','E','X','E'};
    if (resolve_iso9660_path(
            descriptor, explicit_directory_version, directory_scratch,
            iso_sector_reader, boot_file) != Iso9660Error::none ||
        boot_file.extent_lba != 40U || boot_file.data_length != 64U)
        return fail(33);

    // An explicit non-default directory version must not silently fall
    // back to ;1. Failed resolution preserves the caller's output record.
    constexpr std::array<char, 14U> unavailable_directory_version{
        'D','I','R',';','2','/','G','A','M','E','.','E','X','E'};
    boot_file.extent_lba = 0x87654321U;
    if (resolve_iso9660_path(
            descriptor, unavailable_directory_version, directory_scratch,
            iso_sector_reader, boot_file) !=
            Iso9660Error::directory_entry_not_found ||
        boot_file.extent_lba != 0x87654321U)
        return fail(29);

    // Some SYSTEM.CNF files omit the ISO 9660 ;1 version suffix. The
    // resolver should still find the conventional versioned directory entry.
    constexpr std::array<char, 12U> boot_path_without_version{
        'D','I','R','/','G','A','M','E','.','E','X','E'};
    const auto version_fallback_error = resolve_iso9660_path(
        descriptor, boot_path_without_version, directory_scratch,
        iso_sector_reader, boot_file);
    if (version_fallback_error != Iso9660Error::none ||
        boot_file.extent_lba != 40U || boot_file.data_length != 64U) {
        std::fprintf(stderr,
            "[ISO9660] version fallback error=%u extent=%u length=%u\n",
            static_cast<unsigned>(version_fallback_error),
            boot_file.extent_lba, boot_file.data_length);
        return fail(22);
    }

    // An explicitly requested non-default version must not silently fall
    // back to ;1. Failed resolution must also preserve the caller's record.
    constexpr std::array<char, 14U> unavailable_file_version{
        'D','I','R','/','G','A','M','E','.','E','X','E',';','2'};
    const auto resolved_boot_file = boot_file;
    boot_file.extent_lba = 0x12345678U;
    if (resolve_iso9660_path(
            descriptor, unavailable_file_version, directory_scratch,
            iso_sector_reader, boot_file) !=
            Iso9660Error::directory_entry_not_found ||
        boot_file.extent_lba != 0x12345678U)
        return fail(23);
    boot_file = resolved_boot_file;

    // End-to-end filesystem discovery: PVD -> root SYSTEM.CNF -> nested
    // BOOT path -> executable extent, all through the same sector callback.
    std::array<std::uint8_t, 64U> boot_executable_bytes{};
    std::array<std::uint8_t, 64U> system_cnf_scratch{};
    Iso9660BootExecutableInfo boot_info{};
    const auto boot_executable_error = read_iso9660_boot_executable(
        iso_sector_reader, directory_scratch, system_cnf_scratch,
        boot_executable_bytes, boot_info);
    if (boot_executable_error != Iso9660Error::none ||
        boot_info.system_cnf_file.extent_lba != 50U ||
        boot_info.executable_file.extent_lba != 40U ||
        boot_info.executable_size != boot_executable_bytes.size() ||
        boot_executable_bytes.front() != 0xA5U ||
        boot_executable_bytes.back() != 0xA5U) {
        std::fprintf(stderr,
            "[ISO9660] boot pipeline error=%u system=%u executable=%u size=%u\n",
            static_cast<unsigned>(boot_executable_error),
            boot_info.system_cnf_file.extent_lba,
            boot_info.executable_file.extent_lba,
            boot_info.executable_size);
        return fail(24);
    }

    // End-to-end boot discovery through two nested directory levels.
    constexpr std::array<std::uint8_t, 5U> deep_pipeline_subdirectory_name{
        'S','U','B',';','1'};
    constexpr char deep_system_cnf_contents[] =
        "TITLE = NEMESIS\r\nBOOT = cdrom:\\DIR\\SUB\\GAME.EXE;1\r\n";
    std::array<std::uint8_t, 2048U> deep_root_directory{};
    std::array<std::uint8_t, 2048U> deep_first_directory{};
    std::array<std::uint8_t, 2048U> deep_second_directory{};
    make_directory_record_name(
        deep_root_directory, 60U, 2048U, 0x02U, dir_name);
    make_directory_record_name(
        std::span<std::uint8_t>(deep_root_directory).subspan(38U),
        70U, sizeof(deep_system_cnf_contents) - 1U, 0U, system_cnf_name);
    make_directory_record_name(
        deep_first_directory, 61U, 2048U, 0x02U, deep_pipeline_subdirectory_name);
    make_directory_record_name(
        deep_second_directory, 40U, 64U, 0U, game_name);
    const auto deep_boot_reader = [&](
        std::uint32_t lba, std::span<std::uint8_t, 2048U> bytes) {
        if (lba == 16U) {
            std::copy(sector.begin(), sector.end(), bytes.begin());
            return true;
        }
        if (lba == 20U) {
            std::copy(deep_root_directory.begin(),
                      deep_root_directory.end(), bytes.begin());
            return true;
        }
        if (lba == 60U) {
            std::copy(deep_first_directory.begin(),
                      deep_first_directory.end(), bytes.begin());
            return true;
        }
        if (lba == 61U) {
            std::copy(deep_second_directory.begin(),
                      deep_second_directory.end(), bytes.begin());
            return true;
        }
        if (lba == 70U) {
            std::fill(bytes.begin(), bytes.end(), 0U);
            std::copy_n(
                reinterpret_cast<const std::uint8_t*>(deep_system_cnf_contents),
                sizeof(deep_system_cnf_contents) - 1U, bytes.begin());
            return true;
        }
        if (lba == 40U) {
            std::fill(bytes.begin(), bytes.end(), 0xA5U);
            return true;
        }
        return false;
    };
    std::array<std::uint8_t, 64U> deep_system_cnf_scratch{};
    std::array<std::uint8_t, 64U> deep_executable_output{};
    Iso9660BootExecutableInfo deep_boot_info{};
    if (read_iso9660_boot_executable(
            deep_boot_reader, directory_scratch, deep_system_cnf_scratch,
            deep_executable_output, deep_boot_info) != Iso9660Error::none ||
        deep_boot_info.system_cnf_file.extent_lba != 70U ||
        deep_boot_info.executable_file.extent_lba != 40U ||
        deep_boot_info.executable_size != deep_executable_output.size() ||
        deep_executable_output.front() != 0xA5U ||
        deep_executable_output.back() != 0xA5U)
        return fail(39);

    // Exercise descriptor scanning in the complete boot-discovery path,
    // not only in the standalone PVD reader. The PVD is deliberately moved
    // behind a boot record and supplementary descriptor.
    const auto reordered_descriptor_boot_reader = [&](
        std::uint32_t lba, std::span<std::uint8_t, 2048U> bytes) {
        if (lba == 16U || lba == 17U || lba == 19U) {
            std::fill(bytes.begin(), bytes.end(), 0U);
            bytes[1U] = 'C'; bytes[2U] = 'D'; bytes[3U] = '0';
            bytes[4U] = '0'; bytes[5U] = '1'; bytes[6U] = 1U;
            bytes[0U] = lba == 19U ? 255U : (lba == 16U ? 0U : 2U);
            return true;
        }
        if (lba == 18U) {
            std::copy(sector.begin(), sector.end(), bytes.begin());
            return true;
        }
        return iso_sector_reader(lba, bytes);
    };
    Iso9660BootExecutableInfo reordered_descriptor_boot_info{};
    std::array<std::uint8_t, 64U> reordered_descriptor_executable{};
    if (read_iso9660_boot_executable(
            reordered_descriptor_boot_reader, directory_scratch,
            system_cnf_scratch, reordered_descriptor_executable,
            reordered_descriptor_boot_info) != Iso9660Error::none ||
        reordered_descriptor_boot_info.system_cnf_file.extent_lba != 50U ||
        reordered_descriptor_boot_info.executable_file.extent_lba != 40U ||
        reordered_descriptor_executable.front() != 0xA5U ||
        reordered_descriptor_executable.back() != 0xA5U)
        return fail(29);

    // Both caller-owned output buffers are checked before publishing boot
    // metadata. A short SYSTEM.CNF buffer must fail before any sector payload
    // is copied; a short executable buffer must fail after path discovery but
    // before output metadata is committed.
    std::array<std::uint8_t, 8U> short_config_scratch{};
    std::array<std::uint8_t, 64U> protected_executable_output{};
    protected_executable_output.fill(0x5AU);
    Iso9660BootExecutableInfo failed_boot_info{};
    failed_boot_info.executable_size = 0xDEADBEEFU;
    if (read_iso9660_boot_executable(
            iso_sector_reader, directory_scratch, short_config_scratch,
            protected_executable_output, failed_boot_info) !=
            Iso9660Error::output_buffer_too_small ||
        failed_boot_info.executable_size != 0xDEADBEEFU ||
        protected_executable_output.front() != 0x5AU ||
        protected_executable_output.back() != 0x5AU)
        return fail(25);

    std::array<std::uint8_t, 63U> short_executable_output{};
    short_executable_output.fill(0xA5U);
    failed_boot_info = {};
    failed_boot_info.executable_size = 0xDEADBEEFU;
    if (read_iso9660_boot_executable(
            iso_sector_reader, directory_scratch, system_cnf_scratch,
            short_executable_output, failed_boot_info) !=
            Iso9660Error::output_buffer_too_small ||
        failed_boot_info.executable_size != 0xDEADBEEFU ||
        short_executable_output.front() != 0xA5U ||
        short_executable_output.back() != 0xA5U)
        return fail(26);
    
    std::array<std::uint8_t, 64U> executable_prefix{};
    if (read_iso9660_file(
            descriptor, boot_file, executable_prefix, iso_sector_reader) !=
            Iso9660Error::none ||
        executable_prefix.front() != 0xA5U ||
        executable_prefix.back() != 0xA5U)
        return fail(22);

    // SYSTEM.CNF paths are commonly uppercase, but accept ASCII
    // lowercase spelling while matching ISO's uppercase directory records.
    constexpr char lowercase_boot_path[] = "dir/game.exe;1";
    if (resolve_iso9660_path(
            descriptor,
            std::span<const char>(lowercase_boot_path,
                                  sizeof(lowercase_boot_path) - 1U),
            directory_scratch, iso_sector_reader, boot_file) !=
            Iso9660Error::none ||
        boot_file.extent_lba != 40U || boot_file.data_length != 64U)
        return fail(30);

    // Some discs and mastering tools preserve lowercase identifiers.
    // Verify that directory lookup is case-insensitive at every path level.
    const auto lowercase_identifier_reader = [&](
        std::uint32_t lba, std::span<std::uint8_t, 2048U> bytes) {
        if (!iso_sector_reader(lba, bytes)) return false;
        if (lba == 20U || lba == 30U) {
            std::size_t offset = 0U;
            while (offset < bytes.size() && bytes[offset] != 0U) {
                const auto record_length =
                    static_cast<std::size_t>(bytes[offset]);
                if (record_length < 34U ||
                    record_length > bytes.size() - offset)
                    return false;
                const auto identifier_length =
                    static_cast<std::size_t>(bytes[offset + 32U]);
                if (33U + identifier_length > record_length)
                    return false;
                for (std::size_t i = 0U; i < identifier_length; ++i) {
                    auto& character = bytes[offset + 33U + i];
                    if (character >= static_cast<std::uint8_t>('A') &&
                        character <= static_cast<std::uint8_t>('Z'))
                        character = static_cast<std::uint8_t>(
                            character - static_cast<std::uint8_t>('A') +
                            static_cast<std::uint8_t>('a'));
                }
                offset += record_length;
            }
        }
        return true;
    };
    constexpr char mixed_case_boot_path[] = "Dir/Game.Exe;1";
    if (resolve_iso9660_path(
            descriptor,
            std::span<const char>(mixed_case_boot_path,
                                  sizeof(mixed_case_boot_path) - 1U),
            directory_scratch, lowercase_identifier_reader, boot_file) !=
            Iso9660Error::none ||
        boot_file.extent_lba != 40U || boot_file.data_length != 64U)
        return fail(31);

    constexpr char repeated_separator[] = "DIR//GAME.EXE;1";
    if (resolve_iso9660_path(
            descriptor,
            std::span<const char>(repeated_separator,
                                  sizeof(repeated_separator) - 1U),
            directory_scratch, iso_sector_reader, boot_file) !=
        Iso9660Error::invalid_iso_path)
        return fail(25);

    constexpr char trailing_separator[] = "DIR/";
    if (resolve_iso9660_path(
            descriptor,
            std::span<const char>(trailing_separator,
                                  sizeof(trailing_separator) - 1U),
            directory_scratch, iso_sector_reader, boot_file) !=
        Iso9660Error::invalid_iso_path)
        return fail(26);

    constexpr char directory_as_file[] = "DIR";
    if (resolve_iso9660_path(
            descriptor,
            std::span<const char>(directory_as_file,
                                  sizeof(directory_as_file) - 1U),
            directory_scratch, iso_sector_reader, boot_file) !=
        Iso9660Error::invalid_file_record)
        return fail(27);

    constexpr char file_as_directory[] = "DIR/GAME.EXE;1/CHILD";
    if (resolve_iso9660_path(
            descriptor,
            std::span<const char>(file_as_directory,
                                  sizeof(file_as_directory) - 1U),
            directory_scratch, iso_sector_reader, boot_file) !=
        Iso9660Error::path_component_not_directory)
        return fail(23);

    constexpr char no_boot_text[] = "TCB = 4\r\n";
    const auto no_boot_bytes = std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(no_boot_text),
        sizeof(no_boot_text) - 1U);
    if (parse_iso9660_system_cnf(no_boot_bytes, boot_config) !=
        Iso9660Error::boot_entry_not_found)
        return fail(19);

    // Exercise the complete boot-discovery path when SYSTEM.CNF crosses
    // a 2048-byte sector boundary. The BOOT entry deliberately begins in
    // the second sector so the parser cannot pass by reading only the first.
    constexpr char large_boot_line[] = "BOOT = cdrom:\\GAME.EXE;1\r\n";
    std::array<std::uint8_t, 2075U> large_system_cnf{};
    std::fill(large_system_cnf.begin(), large_system_cnf.end(),
              static_cast<std::uint8_t>('X'));
    large_system_cnf[2046U] = '\r';
    large_system_cnf[2047U] = '\n';
    std::copy_n(reinterpret_cast<const std::uint8_t*>(large_boot_line),
                sizeof(large_boot_line) - 1U,
                large_system_cnf.begin() + 2048);
    std::array<std::uint8_t, 2048U> large_root_directory{};
    make_directory_record_name(
        large_root_directory, 50U,
        static_cast<std::uint32_t>(large_system_cnf.size()), 0U,
        system_cnf_name);
    make_directory_record_name(
        std::span<std::uint8_t>(large_root_directory).subspan(46U, 48U),
        40U, 64U, 0U, game_name);
    const auto large_config_reader = [&](
        std::uint32_t lba, std::span<std::uint8_t, 2048U> bytes) {
        if (lba == 20U) {
            std::copy(large_root_directory.begin(),
                      large_root_directory.end(), bytes.begin());
            return true;
        }
        if (lba == 50U || lba == 51U) {
            const auto offset = static_cast<std::size_t>(lba - 50U) * 2048U;
            const auto count = std::min<std::size_t>(
                2048U, large_system_cnf.size() - offset);
            std::fill(bytes.begin(), bytes.end(), 0U);
            std::copy_n(large_system_cnf.begin() +
                            static_cast<std::ptrdiff_t>(offset),
                        count, bytes.begin());
            return true;
        }
        return iso_sector_reader(lba, bytes);
    };
    std::array<std::uint8_t, 2080U> large_config_scratch{};
    Iso9660BootExecutableInfo large_boot_info{};
    if (read_iso9660_boot_executable(
            large_config_reader, directory_scratch, large_config_scratch,
            boot_executable_bytes, large_boot_info) != Iso9660Error::none ||
        large_boot_info.system_cnf_file.data_length !=
            large_system_cnf.size() ||
        large_boot_info.executable_file.extent_lba != 40U ||
        large_boot_info.executable_size != boot_executable_bytes.size())
        return fail(27);

    // The root directory itself may span multiple logical blocks. Keep
    // SYSTEM.CNF and its sibling directory in the second block so discovery
    // must read the complete directory extent before matching either entry.
    auto multi_block_root_pvd = sector;
    put_both32(multi_block_root_pvd, 156U + 10U, 4096U);
    std::array<std::uint8_t, 2048U> multi_block_root_second{};
    make_directory_record_name(
        multi_block_root_second, 30U, 4096U, 0x02U, dir_name);
    make_directory_record_name(
        std::span<std::uint8_t>(multi_block_root_second).subspan(38U, 48U),
        50U, sizeof(system_cnf_contents) - 1U, 0U, system_cnf_name);
    const auto multi_block_root_reader = [&](
        std::uint32_t lba, std::span<std::uint8_t, 2048U> bytes) {
        if (lba == 16U) {
            std::copy(multi_block_root_pvd.begin(),
                      multi_block_root_pvd.end(), bytes.begin());
            return true;
        }
        if (lba == 20U) {
            std::fill(bytes.begin(), bytes.end(), 0U);
            return true;
        }
        if (lba == 21U) {
            std::copy(multi_block_root_second.begin(),
                      multi_block_root_second.end(), bytes.begin());
            return true;
        }
        return iso_sector_reader(lba, bytes);
    };
    std::array<std::uint8_t, 4096U> multi_block_directory_scratch{};
    std::array<std::uint8_t, 64U> multi_block_config_scratch{};
    std::array<std::uint8_t, 64U> multi_block_executable_output{};
    Iso9660BootExecutableInfo multi_block_boot_info{};
    if (read_iso9660_boot_executable(
            multi_block_root_reader, multi_block_directory_scratch,
            multi_block_config_scratch, multi_block_executable_output,
            multi_block_boot_info) !=
            Iso9660Error::none ||
        multi_block_boot_info.system_cnf_file.extent_lba != 50U ||
        multi_block_boot_info.executable_file.extent_lba != 40U ||
        multi_block_boot_info.executable_size !=
            multi_block_executable_output.size() ||
        multi_block_executable_output.front() != 0xA5U ||
        multi_block_executable_output.back() != 0xA5U)
        return fail(28);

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

    // Interleaved ISO files must not be interpreted as contiguous extents.
    record[26U] = 2U;
    record[27U] = 3U;
    if (parse_iso9660_directory_record(record, parsed) !=
            Iso9660Error::none ||
        parsed.file_unit_size != 2U || parsed.interleave_gap_size != 3U)
        return fail(31);
    auto interleaved_file = parsed;
    interleaved_file.volume_sequence_number = descriptor.volume_sequence_number;
    std::array<std::uint8_t, 4096U> interleaved_output{};
    if (read_iso9660_file(
            descriptor, interleaved_file, interleaved_output,
            [](std::uint32_t, std::span<std::uint8_t, 2048U>) {
                return true;
            }) != Iso9660Error::unsupported_interleaving)
        return fail(32);
    record[26U] = 0U;
    record[27U] = 0U;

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

    // The streaming lookup must continue into the second logical block
    // without requiring a 4096-byte directory allocation.
    auto streaming_root = descriptor.root_directory;
    streaming_root.data_length = 4096U;
    streaming_root.extent_lba = 200U;
    std::array<std::uint8_t, 2048U> streaming_first{};
    std::array<std::uint8_t, 2048U> streaming_second{};
    constexpr std::array<std::uint8_t, 8U> decoy_name{
        'D','E','C','O','Y',';','1',' '};
    make_directory_record_name(streaming_first, 70U, 1U, 0U, decoy_name);
    make_directory_record_name(streaming_second, 90U, 128U, 0U, system_cnf);
    std::uint32_t streaming_reads = 0U;
    const auto streaming_reader = [&](std::uint32_t lba,
        std::span<std::uint8_t, 2048U> bytes) {
        ++streaming_reads;
        if (lba == 200U) {
            std::copy(streaming_first.begin(), streaming_first.end(), bytes.begin());
            return true;
        }
        if (lba == 201U) {
            std::copy(streaming_second.begin(), streaming_second.end(), bytes.begin());
            return true;
        }
        return false;
    };
    found.extent_lba = 0xA5A5A5A5U;
    if (find_iso9660_directory_entry_in_extent(
            descriptor, streaming_root, system_cnf, streaming_reader, found) !=
            Iso9660Error::none ||
        streaming_reads != 2U || found.extent_lba != 90U ||
        found.data_length != 128U)
        return fail(34);

    // A transport failure in a later directory block must not publish a
    // candidate found nowhere, nor alter the caller's previous result.
    streaming_reads = 0U;
    found.extent_lba = 0x5A5A5A5AU;
    const auto streaming_failure_reader = [&](std::uint32_t lba,
        std::span<std::uint8_t, 2048U> bytes) {
        ++streaming_reads;
        if (lba == 200U) {
            std::copy(streaming_first.begin(), streaming_first.end(), bytes.begin());
            return true;
        }
        return false;
    };
    if (find_iso9660_directory_entry_in_extent(
            descriptor, streaming_root, system_cnf,
            streaming_failure_reader, found) !=
            Iso9660Error::sector_read_failed ||
        streaming_reads != 2U || found.extent_lba != 0x5A5A5A5AU)
        return fail(35);

    // Exercise a directory extent larger than the three-block guest BIOS
    // fixture: the host streaming lookup must read five sectors and honor
    // the 512-byte valid tail in the final sector.
    auto five_block_root = descriptor.root_directory;
    five_block_root.extent_lba = 300U;
    five_block_root.data_length = 4U * 2048U + 512U;
    std::array<std::array<std::uint8_t, 2048U>, 5U> five_block_data{};
    for (auto& block : five_block_data)
        make_directory_record_name(block, 70U, 1U, 0U, decoy_name);
    make_directory_record_name(
        std::span<std::uint8_t>(five_block_data[4U]).first(512U),
        95U, 333U, 0U, system_cnf);
    std::uint32_t five_block_reads = 0U;
    const auto five_block_reader = [&](std::uint32_t lba,
        std::span<std::uint8_t, 2048U> bytes) {
        if (lba < 300U || lba >= 305U) return false;
        ++five_block_reads;
        std::copy(five_block_data[lba - 300U].begin(),
                  five_block_data[lba - 300U].end(), bytes.begin());
        return true;
    };
    found.extent_lba = 0xC3C3C3C3U;
    if (find_iso9660_directory_entry_in_extent(
            descriptor, five_block_root, system_cnf, five_block_reader, found) !=
            Iso9660Error::none || five_block_reads != 5U ||
        found.extent_lba != 95U || found.data_length != 333U)
        return fail(36);

    // A failed read of the partial final block must not publish a result or
    // modify the caller's previous directory-record value.
    five_block_reads = 0U;
    found.extent_lba = 0xD4D4D4D4U;
    const auto five_block_failure_reader = [&](std::uint32_t lba,
        std::span<std::uint8_t, 2048U> bytes) {
        ++five_block_reads;
        if (lba < 300U || lba >= 304U) return false;
        std::copy(five_block_data[lba - 300U].begin(),
                  five_block_data[lba - 300U].end(), bytes.begin());
        return true;
    };
    if (find_iso9660_directory_entry_in_extent(
            descriptor, five_block_root, system_cnf,
            five_block_failure_reader, found) !=
            Iso9660Error::sector_read_failed || five_block_reads != 5U ||
        found.extent_lba != 0xD4D4D4D4U)
        return fail(37);

    // Resolve a path with more than one nested directory component.
    // Each directory is fetched independently through the one-sector scratch.
    constexpr std::array<std::uint8_t, 5U> subdirectory_name{
        'S','U','B',';','1'};
    std::array<std::uint8_t, 2048U> deep_root{};
    std::array<std::uint8_t, 2048U> deep_level_one{};
    std::array<std::uint8_t, 2048U> deep_level_two{};
    make_directory_record_name(deep_root, 60U, 2048U, 0x02U, dir_name);
    make_directory_record_name(deep_level_one, 61U, 2048U, 0x02U,
                               subdirectory_name);
    make_directory_record_name(deep_level_two, 40U, 64U, 0U, game_name);
    const auto deep_path_reader = [&](std::uint32_t lba,
        std::span<std::uint8_t, 2048U> bytes) {
        if (lba == 20U) {
            std::copy(deep_root.begin(), deep_root.end(), bytes.begin());
            return true;
        }
        if (lba == 60U) {
            std::copy(deep_level_one.begin(), deep_level_one.end(), bytes.begin());
            return true;
        }
        if (lba == 61U) {
            std::copy(deep_level_two.begin(), deep_level_two.end(), bytes.begin());
            return true;
        }
        return false;
    };
    // Include the explicit ISO version suffix on the final file component.
    constexpr std::array<char, 22U> deep_boot_path_iso{
        'D','I','R',';','1','/','S','U','B',';','1','/','G','A','M','E','.','E','X','E',';','1'};
    if (resolve_iso9660_path(
            descriptor, deep_boot_path_iso, directory_scratch,
            deep_path_reader, boot_file) != Iso9660Error::none ||
        boot_file.extent_lba != 40U || boot_file.data_length != 64U)
        return fail(38);

    // Each nested directory may itself span multiple logical blocks.
    // Put the next component only in the second block at both directory levels
    // to prove path traversal streams every extent independently.
    std::array<std::uint8_t, 4096U> deep_level_one_multi{};
    std::array<std::uint8_t, 4096U> deep_level_two_multi{};
    make_directory_record_name(
        deep_level_one_multi, 80U, 1U, 0U, decoy_name);
    make_directory_record_name(
        std::span<std::uint8_t>(deep_level_one_multi).subspan(2048U),
        70U, 4096U, 0x02U, subdirectory_name);
    make_directory_record_name(
        deep_level_two_multi, 81U, 1U, 0U, decoy_name);
    make_directory_record_name(
        std::span<std::uint8_t>(deep_level_two_multi).subspan(2048U),
        40U, 64U, 0U, game_name);
    std::uint32_t nested_stream_reads = 0U;
    const auto nested_stream_reader = [&](std::uint32_t lba,
        std::span<std::uint8_t, 2048U> bytes) {
        ++nested_stream_reads;
        if (lba == 20U) {
            std::copy(deep_root.begin(), deep_root.end(), bytes.begin());
            return true;
        }
        if (lba == 60U || lba == 61U) {
            const auto offset = static_cast<std::size_t>(lba - 60U) * 2048U;
            std::copy_n(deep_level_one_multi.begin() +
                            static_cast<std::ptrdiff_t>(offset),
                        2048U, bytes.begin());
            return true;
        }
        if (lba == 70U || lba == 71U) {
            const auto offset = static_cast<std::size_t>(lba - 70U) * 2048U;
            std::copy_n(deep_level_two_multi.begin() +
                            static_cast<std::ptrdiff_t>(offset),
                        2048U, bytes.begin());
            return true;
        }
        return false;
    };
    deep_root.fill(0U);
    make_directory_record_name(deep_root, 60U, 4096U, 0x02U, dir_name);
    nested_stream_reads = 0U;
    if (resolve_iso9660_path(
            descriptor, deep_boot_path_iso, directory_scratch,
            nested_stream_reader, boot_file) != Iso9660Error::none ||
        nested_stream_reads != 5U || boot_file.extent_lba != 40U ||
        boot_file.data_length != 64U)
        return fail(39);

    std::uint32_t failed_nested_reads = 0U;
    const auto failed_nested_reader = [&](std::uint32_t lba,
        std::span<std::uint8_t, 2048U> bytes) {
        ++failed_nested_reads;
        if (lba == 71U) return false;
        return nested_stream_reader(lba, bytes);
    };
    boot_file.extent_lba = 0xE5E5E5E5U;
    if (resolve_iso9660_path(
            descriptor, deep_boot_path_iso, directory_scratch,
            failed_nested_reader, boot_file) != Iso9660Error::sector_read_failed ||
        failed_nested_reads != 5U || boot_file.extent_lba != 0xE5E5E5E5U)
        return fail(40);

    std::array<std::uint8_t, 4096U> crossing{};
    for (std::size_t i = 0U; i < 60U; ++i)
        make_directory_record(
            std::span<std::uint8_t>(crossing).subspan(i * 34U, 34U),
            10U, 1U, 0U, static_cast<std::uint8_t>('A'));
    make_directory_record_name(
        std::span<std::uint8_t>(crossing).subspan(2040U, 48U),
        90U, 128U, 0U, system_cnf);
    if (find_iso9660_directory_entry(crossing, system_cnf, found) !=
        Iso9660Error::invalid_directory_data)
        return fail(10);


    auto file = found;
    file.extent_lba = 100U;
    file.data_length = 2050U;
    std::array<std::uint8_t, 2050U> file_bytes{};
    std::uint32_t read_count = 0U;
    const auto sector_reader = [&read_count](
        std::uint32_t lba, std::span<std::uint8_t, 2048U> bytes) {
        if (lba != 100U + read_count) return false;
        const auto value = static_cast<std::uint8_t>(0x11U + read_count);
        std::fill(bytes.begin(), bytes.end(), value);
        ++read_count;
        return true;
    };
    if (read_iso9660_file(
            descriptor, file, file_bytes, sector_reader) != Iso9660Error::none ||
        read_count != 2U || file_bytes[0U] != 0x11U ||
        file_bytes[2047U] != 0x11U || file_bytes[2048U] != 0x12U ||
        file_bytes[2049U] != 0x12U)
        return fail(11);

    // If a later sector fails, the destination must retain its old contents.
    std::array<std::uint8_t, 2050U> failed_read_output{};
    failed_read_output.fill(0xA5U);
    const auto failing_sector_reader = [](
        std::uint32_t lba, std::span<std::uint8_t, 2048U> bytes) {
        if (lba == 101U) return false;
        std::fill(bytes.begin(), bytes.end(), 0x3CU);
        return true;
    };
    if (read_iso9660_file(
            descriptor, file, failed_read_output, failing_sector_reader) !=
            Iso9660Error::sector_read_failed ||
        failed_read_output.front() != 0xA5U ||
        failed_read_output.back() != 0xA5U)
        return fail(21);

    std::array<std::uint8_t, 16U> too_small{};
    if (read_iso9660_file(
            descriptor, file, too_small, sector_reader) !=
        Iso9660Error::output_buffer_too_small)
        return fail(12);

    auto invalid_file = file;
    invalid_file.extent_lba = 1199U;
    if (read_iso9660_file(
            descriptor, invalid_file, file_bytes, sector_reader) !=
        Iso9660Error::invalid_file_record)
        return fail(13);

    invalid_file = file;
    invalid_file.flags = 0x80U;
    if (read_iso9660_file(
            descriptor, invalid_file, file_bytes, sector_reader) !=
        Iso9660Error::unsupported_multi_extent)
        return fail(14);

    invalid_file = file;
    invalid_file.data_length = 0U;
    read_count = 0U;
    if (read_iso9660_file(
            descriptor, invalid_file, file_bytes, sector_reader) !=
            Iso9660Error::none || read_count != 0U)
        return fail(20);

    record[14U] ^= 0x80U;
    if (parse_iso9660_directory_record(record, parsed) !=
        Iso9660Error::inconsistent_both_endian_value) return fail(99);
    return true;
}
