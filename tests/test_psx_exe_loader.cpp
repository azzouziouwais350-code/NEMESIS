#include <nemesis/mips/psx_exe_loader.hpp>
#include <nemesis/mips/interpreter.hpp>
#include <nemesis/mips/exception.hpp>
#include <nemesis/mips/psx_bus.hpp>
#include <nemesis/mips/psx_boot_machine.hpp>
#include <nemesis/mips/cdrom_sector_source.hpp>
#include <nemesis/disc/disc_image_track_source.hpp>

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <cstring>
#include <cstdio>
#include <vector>

namespace {

auto write_u32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value)
    -> void {
    for (std::uint32_t i = 0; i < 4U; ++i) {
        bytes[offset + i] = static_cast<std::byte>(value >> (i * 8U));
    }
}

auto make_executable() -> std::vector<std::byte> {
    std::vector<std::byte> file(nemesis::psx_exe_header_size + 0x800U);
    constexpr char magic[] = "PS-X EXE";
    for (std::size_t i = 0; i < sizeof(magic) - 1U; ++i) {
        file[i] = static_cast<std::byte>(magic[i]);
    }
    write_u32(file, 0x10U, 0x80010000U);
    write_u32(file, 0x14U, 0x12345678U);
    write_u32(file, 0x18U, 0x80010000U);
    write_u32(file, 0x1CU, 0x800U);
    write_u32(file, 0x28U, 0x80011000U);
    write_u32(file, 0x2CU, 4U);
    write_u32(file, 0x30U, 0x801F0000U);
    write_u32(file, 0x34U, 0x00001000U);
    write_u32(file, nemesis::psx_exe_header_size, 0x2408002AU);
    write_u32(file, nemesis::psx_exe_header_size + 4U, 0x25090001U);
    write_u32(file, nemesis::psx_exe_header_size + 8U, 0x3C0AA002U);
    write_u32(file, nemesis::psx_exe_header_size + 12U, 0x240B5A5AU);
    write_u32(file, nemesis::psx_exe_header_size + 16U, 0xAD4B0000U);
    return file;
}


class SyntheticBootDisc final : public nemesis::mips::CdromSectorSource {
public:
    std::vector<std::array<std::uint8_t, 2048U>> sectors =
        std::vector<std::array<std::uint8_t, 2048U>>(4600U);
    std::uint32_t failing_absolute_lba{0xFFFFFFFFU};
    std::uint8_t data_track_number{1U};
    std::uint32_t data_track_start_lba{150U};

    auto read_user_data_sector(
        std::uint32_t absolute_lba,
        std::span<std::uint8_t> destination) noexcept -> bool override {
        if (absolute_lba == failing_absolute_lba ||
            absolute_lba < data_track_start_lba ||
            destination.size() != 2048U)
            return false;
        const auto iso_lba = absolute_lba - data_track_start_lba;
        if (iso_lba >= sectors.size()) return false;
        std::copy(sectors[iso_lba].begin(), sectors[iso_lba].end(),
                  destination.begin());
        return true;
    }

    auto get_track_range(
        std::uint8_t& first, std::uint8_t& last) const noexcept
        -> bool override {
        first = 1U;
        last = data_track_number;
        return true;
    }

    auto get_track_start_lba(
        std::uint8_t track, std::uint32_t& absolute_lba) const noexcept
        -> bool override {
        if (track != data_track_number) return false;
        absolute_lba = data_track_start_lba;
        return true;
    }
};

auto put_both16(
    std::span<std::uint8_t> bytes, std::size_t offset,
    std::uint16_t value) -> void {
    bytes[offset] = static_cast<std::uint8_t>(value);
    bytes[offset + 1U] = static_cast<std::uint8_t>(value >> 8U);
    bytes[offset + 2U] = static_cast<std::uint8_t>(value >> 8U);
    bytes[offset + 3U] = static_cast<std::uint8_t>(value);
}

auto put_both32(
    std::span<std::uint8_t> bytes, std::size_t offset,
    std::uint32_t value) -> void {
    for (unsigned i = 0U; i < 4U; ++i) {
        bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8U));
        bytes[offset + 4U + i] =
            static_cast<std::uint8_t>(value >> ((3U - i) * 8U));
    }
}

auto make_iso_record(
    std::span<std::uint8_t> bytes, std::uint32_t extent,
    std::uint32_t size, std::uint8_t flags,
    std::span<const std::uint8_t> identifier) -> std::size_t {
    const auto padding = (identifier.size() & 1U) == 0U ? 1U : 0U;
    const auto length = 33U + identifier.size() + padding;
    bytes[0U] = static_cast<std::uint8_t>(length);
    put_both32(bytes, 2U, extent);
    put_both32(bytes, 10U, size);
    bytes[25U] = flags;
    put_both16(bytes, 28U, 1U);
    bytes[32U] = static_cast<std::uint8_t>(identifier.size());
    std::copy(identifier.begin(), identifier.end(), bytes.begin() + 33);
    return length;
}

auto populate_synthetic_boot_disc(
    SyntheticBootDisc& disc, std::span<const std::byte> executable,
    bool config_spans_sectors = false, bool nested_executable = false,
    std::uint32_t root_directory_lba = 20U,
    bool reverse_root_entries = false,
    bool root_spans_sectors = false,
    bool insert_unrelated_entry = false,
    bool root_spans_three_blocks = false,
    std::uint32_t root_directory_size_override = 0U) -> bool {
    const auto config_lba = root_directory_lba +
        (root_spans_three_blocks ? 3U : (root_spans_sectors ? 2U : 1U));
    const auto nested_directory_lba = root_directory_lba +
        (root_spans_three_blocks ? 6U : (root_spans_sectors ? 5U : 4U));
    const auto executable_lba = nested_executable
        ? nested_directory_lba + 1U
        : config_lba + (config_spans_sectors ? 2U : 1U);
    auto pvd = std::span<std::uint8_t>(disc.sectors[16U]);
    pvd[0U] = 1U;
    pvd[1U] = 'C'; pvd[2U] = 'D'; pvd[3U] = '0';
    pvd[4U] = '0'; pvd[5U] = '1'; pvd[6U] = 1U;
    put_both32(pvd, 80U, static_cast<std::uint32_t>(disc.sectors.size()));
    put_both16(pvd, 120U, 1U);
    put_both16(pvd, 124U, 1U);
    put_both16(pvd, 128U, 2048U);
    constexpr std::array<std::uint8_t, 1U> root_id{0U};
    const auto root_directory_size = root_directory_size_override != 0U
        ? root_directory_size_override
        : (root_spans_three_blocks ? 6144U :
            (root_spans_sectors ? 4096U : 2048U));
    make_iso_record(pvd.subspan(156U, 34U), root_directory_lba,
                    root_directory_size, 0x02U, root_id);

    constexpr std::array<std::uint8_t, 12U> config_id{
        'S','Y','S','T','E','M','.','C','N','F',';','1'};
    constexpr std::array<std::uint8_t, 13U> executable_id{
        'S','L','U','S','_','0','0','9','.','2','3',';','1'};
    constexpr std::array<std::uint8_t, 6U> directory_id{
        'S','U','B','D','I','R'};
    constexpr char flat_config[] = "TITLE = NEMESIS\r\nBOOT = cdrom:\\SLUS_009.23;1\r\n";
    constexpr char nested_config[] = "TITLE = NEMESIS\r\nBOOT = cdrom:\\SUBDIR\\SLUS_009.23;1\r\n";
    const auto* config = nested_executable ? nested_config : flat_config;
    const auto config_size = nested_executable
        ? sizeof(nested_config) - 1U : sizeof(flat_config) - 1U;
    std::vector<std::uint8_t> config_bytes(
        config_spans_sectors ? 2100U : config_size, ' ');
    const auto config_offset = config_spans_sectors ? 2040U : 0U;
    std::copy_n(reinterpret_cast<const std::uint8_t*>(config),
                config_size, config_bytes.begin() +
                    static_cast<std::ptrdiff_t>(config_offset));
    auto root = std::span<std::uint8_t>(disc.sectors[
        root_directory_lba + (root_spans_three_blocks ? 2U :
            (root_spans_sectors ? 1U : 0U))]);
    const auto first_length = make_iso_record(
        root, config_lba, static_cast<std::uint32_t>(config_bytes.size()),
        0U, config_id);
    constexpr std::array<std::uint8_t, 10U> unrelated_id{
        'N','O','P','E','.','E','X','E',';','1'};
    const auto unrelated_length = insert_unrelated_entry
        ? make_iso_record(root.subspan(first_length), 60U, 1U, 0U,
                          unrelated_id)
        : 0U;
    const auto executable_record_offset = first_length + unrelated_length;
    const auto second_length = make_iso_record(
        root.subspan(executable_record_offset),
        nested_executable ? nested_directory_lba : executable_lba,
        nested_executable ? 2048U :
            static_cast<std::uint32_t>(executable.size()),
        nested_executable ? 0x02U : 0U,
        nested_executable
            ? std::span<const std::uint8_t>(directory_id)
            : std::span<const std::uint8_t>(executable_id));
    if (reverse_root_entries) {
        std::array<std::uint8_t, 255U> config_record{};
        std::array<std::uint8_t, 255U> executable_record{};
        std::array<std::uint8_t, 255U> unrelated_record{};
        std::copy_n(root.begin(), first_length, config_record.begin());
        std::copy_n(root.begin() +
                        static_cast<std::ptrdiff_t>(executable_record_offset),
                    second_length, executable_record.begin());
        if (insert_unrelated_entry)
            std::copy_n(root.begin() +
                            static_cast<std::ptrdiff_t>(first_length),
                        unrelated_length, unrelated_record.begin());
        std::fill(root.begin(), root.end(), 0U);
        if (insert_unrelated_entry) {
            std::copy_n(unrelated_record.begin(), unrelated_length, root.begin());
            std::copy_n(executable_record.begin(), second_length,
                        root.begin() + static_cast<std::ptrdiff_t>(unrelated_length));
            std::copy_n(config_record.begin(), first_length,
                root.begin() + static_cast<std::ptrdiff_t>(
                    unrelated_length + second_length));
        } else {
            std::copy_n(executable_record.begin(), second_length, root.begin());
            std::copy_n(config_record.begin(), first_length,
                root.begin() + static_cast<std::ptrdiff_t>(second_length));
        }
    }
    if (nested_executable) {
        make_iso_record(std::span<std::uint8_t>(disc.sectors[nested_directory_lba]),
                        executable_lba, static_cast<std::uint32_t>(
                            executable.size()), 0U, executable_id);
    }
    for (std::size_t offset = 0U; offset < config_bytes.size(); ++offset) {
        const auto sector = config_lba + static_cast<std::uint32_t>(offset / 2048U);
        const auto lane = offset % 2048U;
        disc.sectors[sector][lane] = config_bytes[offset];
    }
    for (std::size_t offset = 0U; offset < executable.size(); ++offset) {
        const auto sector = executable_lba + offset / 2048U;
        const auto lane = offset % 2048U;
        disc.sectors[sector][lane] =
            std::to_integer<std::uint8_t>(executable[offset]);
    }
    return true;
}


auto check_cue_disc_boot_handoff() -> bool {
    const auto fail = [](int line) noexcept {
        std::fprintf(stderr, "[BOOT] failure at line %d\\n", line);
        return false;
    };
    const auto unique = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = std::filesystem::temp_directory_path() /
        ("nemesis-psx-boot-" + unique);
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    if (ec) return fail(__LINE__);
    struct Cleanup final {
        std::filesystem::path path;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } cleanup{root};

    SyntheticBootDisc fixture{};
    auto executable = make_executable();
    executable.resize(nemesis::psx_exe_header_size + 0x17FFU);
    write_u32(executable, 0x1CU, 0x17FFU);
    write_u32(executable, 0x28U, 0x80012000U);
    write_u32(executable, 0x2CU, 6U);
    write_u32(executable, nemesis::psx_exe_header_size + 0x17F8U,
              0xC0DEC0DEU);
    executable[nemesis::psx_exe_header_size + 0x17FCU] = std::byte{0xA1U};
    executable[nemesis::psx_exe_header_size + 0x17FDU] = std::byte{0xB2U};
    executable[nemesis::psx_exe_header_size + 0x17FEU] = std::byte{0xC3U};
    // Keep the guest-visible root extent away from the previous fixture LBA,
    // and make its final logical block partial (5000 bytes total). The guest
    // must use the PVD-advertised byte length rather than a fixed 6144-byte bound.
    if (!populate_synthetic_boot_disc(
            fixture, executable, false, false, 4200U, true, true, true, true, 5000U))
        return fail(__LINE__);
    const auto bin_path = root / "boot.bin";
    const auto cue_path = root / "boot.cue";
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) return fail(__LINE__);
        for (const auto& sector : fixture.sectors) {
            bin.write(reinterpret_cast<const char*>(sector.data()),
                      static_cast<std::streamsize>(sector.size()));
        }
        if (!bin) return fail(__LINE__);
    }
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) return fail(__LINE__);
        cue << "FILE \"boot.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\n"
               "INDEX 01 00:00:00\n";
        if (!cue) return fail(__LINE__);
    }

    // Exercise TOC-based automatic track selection through a real
    // CUE/BIN DiscImageTrackSource, not only the synthetic sector-source API.
    nemesis::mips::PsxBootMachine automatic_track_machine{};
    if (automatic_track_machine.insert_disc(cue_path) !=
            nemesis::mips::PsxBootMachineMediaError::none)
        return fail(__LINE__);
    std::array<std::uint8_t, 2048U> automatic_directory{};
    std::array<std::uint8_t, 128U> automatic_config{};
    std::array<std::byte, 0x5000U> automatic_executable{};
    const auto automatic_boot = automatic_track_machine.load_disc_executable(
        automatic_directory, automatic_config, automatic_executable);
    if (!automatic_boot ||
        automatic_boot.executable_size != executable.size() ||
        automatic_track_machine.cpu().pc() != 0x80010000U ||
        automatic_track_machine.step() != nemesis::mips::StepResult::executed ||
        automatic_track_machine.cpu().read_gpr(8U) != 42U)
        return fail(__LINE__);

    // Build a valid PlayStation mixed-mode CUE/BIN: data remains on
    // track 01 and CD-DA follows on track 02. INDEX 00/01 gives track 01
    // a two-sector pregap, so ISO LBAs must be translated from INDEX 01.
    const auto mixed_mode_data_path = root / "boot-mixed-data.bin";
    {
        std::ofstream bin(mixed_mode_data_path, std::ios::binary);
        if (!bin) return fail(__LINE__);
        const std::array<std::uint8_t, 2048U> data_pregap{};
        bin.write(reinterpret_cast<const char*>(data_pregap.data()),
                  static_cast<std::streamsize>(data_pregap.size()));
        bin.write(reinterpret_cast<const char*>(data_pregap.data()),
                  static_cast<std::streamsize>(data_pregap.size()));
        for (const auto& sector : fixture.sectors) {
            bin.write(reinterpret_cast<const char*>(sector.data()),
                      static_cast<std::streamsize>(sector.size()));
        }
        if (!bin) return fail(__LINE__);
    }
    const auto mixed_mode_audio_path = root / "boot-mixed-audio.bin";
    {
        std::ofstream bin(mixed_mode_audio_path, std::ios::binary);
        if (!bin) return fail(__LINE__);
        const std::array<std::uint8_t, 2352U> audio_sector{};
        bin.write(reinterpret_cast<const char*>(audio_sector.data()),
                  static_cast<std::streamsize>(audio_sector.size()));
        if (!bin) return fail(__LINE__);
    }
    const auto mixed_mode_cue_path = root / "boot-mixed.cue";
    {
        std::ofstream cue(mixed_mode_cue_path, std::ios::binary);
        if (!cue) return fail(__LINE__);
        cue << "FILE \"boot-mixed-data.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\n"
               "INDEX 00 00:00:00\n"
               "INDEX 01 00:00:02\n"
               "FILE \"boot-mixed-audio.bin\" BINARY\n"
               "TRACK 02 AUDIO\n"
               "INDEX 01 00:00:00\n";
        if (!cue) return fail(__LINE__);
    }
    nemesis::mips::PsxBootMachine mixed_mode_machine{};
    if (mixed_mode_machine.insert_disc(mixed_mode_cue_path) !=
            nemesis::mips::PsxBootMachineMediaError::none)
        return fail(__LINE__);
    std::array<std::uint8_t, 2048U> mixed_mode_directory{};
    std::array<std::uint8_t, 128U> mixed_mode_config{};
    std::array<std::byte, 0x5000U> mixed_mode_executable{};
    const auto mixed_mode_boot = mixed_mode_machine.load_disc_executable(
        1U, mixed_mode_directory, mixed_mode_config, mixed_mode_executable);
    if (!mixed_mode_boot ||
        mixed_mode_boot.executable_size != executable.size() ||
        mixed_mode_machine.cpu().pc() != 0x80010000U ||
        mixed_mode_machine.step() != nemesis::mips::StepResult::executed ||
        mixed_mode_machine.cpu().read_gpr(8U) != 42U)
        return fail(__LINE__);

    nemesis::mips::PsxBootMachine automatic_mixed_mode_machine{};
    if (automatic_mixed_mode_machine.insert_disc(mixed_mode_cue_path) !=
            nemesis::mips::PsxBootMachineMediaError::none)
        return fail(__LINE__);
    const auto automatic_mixed_mode_boot =
        automatic_mixed_mode_machine.load_disc_executable(
            automatic_directory, automatic_config, automatic_executable);
    if (!automatic_mixed_mode_boot ||
        automatic_mixed_mode_boot.executable_size != executable.size() ||
        automatic_mixed_mode_machine.cpu().pc() != 0x80010000U ||
        automatic_mixed_mode_machine.step() != nemesis::mips::StepResult::executed ||
        automatic_mixed_mode_machine.cpu().read_gpr(8U) != 42U)
        return fail(__LINE__);

    // The boot-machine owner keeps the bus, BIOS, DiscImage and its
    // non-owning CD-ROM adapter in one stable lifetime. The synthetic BIOS
    // program below exercises guest CD-ROM commands and sector delivery; it
    // is not the retail firmware's complete disc-boot sequence.
    nemesis::mips::PsxBootMachine machine{};
    const auto run_guest_program_until_pc =
        [&machine](std::uint32_t stop_pc, std::size_t max_steps) -> bool {
            for (std::size_t step = 0U; step < max_steps; ++step) {
                if (machine.cpu().pc() == stop_pc) return true;
                const auto result = machine.step();
                if (result != nemesis::mips::StepResult::executed) {
                    std::uint32_t fault_instruction = 0U;
                    const auto epc = machine.cpu().read_cop0(
                        nemesis::mips::cop0_epc);
                    (void)machine.bus().read32(epc, fault_instruction);
                    std::fprintf(stderr,
                        "[BOOT] guest routine stopped at pc=%08X result=%u target=%08X EPC=%08X Cause=%08X instruction=%08X\\n",
                        machine.cpu().pc(), static_cast<unsigned>(result), stop_pc,
                        epc, machine.cpu().read_cop0(nemesis::mips::cop0_cause),
                        fault_instruction);
                    return false;
                }
            }
            std::uint32_t pvd_root_size = 0U;
            std::uint8_t root_first_record_length = 0U;
            std::uint8_t root_first_identifier_length = 0U;
            std::array<std::uint8_t, 13U> root_first_identifier{};
            (void)machine.bus().read32(0x00009004U, pvd_root_size);
            (void)machine.bus().read8(0x00006000U, root_first_record_length);
            (void)machine.bus().read8(0x00006020U, root_first_identifier_length);
            for (std::size_t i = 0U; i < root_first_identifier.size(); ++i)
                (void)machine.bus().read8(0x00006021U + static_cast<std::uint32_t>(i),
                    root_first_identifier[i]);
            std::fprintf(stderr,
                "[BOOT] guest routine step limit pc=%08X target=%08X r2=%08X r3=%08X r6=%08X r7=%08X r9=%08X r10=%08X r11=%08X r13=%08X r14=%08X root_size=%u record_len=%u id_len=%u id=%.*s\\n",
                machine.cpu().pc(), stop_pc, machine.cpu().read_gpr(2U),
                machine.cpu().read_gpr(3U), machine.cpu().read_gpr(6U),
                machine.cpu().read_gpr(7U), machine.cpu().read_gpr(9U),
                machine.cpu().read_gpr(10U), machine.cpu().read_gpr(11U),
                machine.cpu().read_gpr(13U), machine.cpu().read_gpr(14U),
                pvd_root_size, root_first_record_length,
                root_first_identifier_length,
                static_cast<int>(root_first_identifier.size()),
                reinterpret_cast<const char*>(root_first_identifier.data()));
            return machine.cpu().pc() == stop_pc;
        };
    if (machine.reset_for_bios_boot() !=
            nemesis::mips::PsxBootMachineMediaError::bios_not_loaded)
        return fail(__LINE__);
    std::vector<std::byte> bios(nemesis::mips::PsxBus::bios_rom_size);
    // BIOS helper table converts minute/second/frame values to BCD after
    // guest code performs the full LBA-to-MSF divisions.
    for (std::uint32_t value = 0U; value < 100U; ++value) {
        const auto bcd = static_cast<std::uint8_t>(
            ((value / 10U) << 4U) | (value % 10U));
        bios[0x1000U + value] = static_cast<std::byte>(bcd);
    }
    // Synthetic firmware program: guest MIPS code configures Setloc/ReadS,
    // enables the CD-ROM data request, and programs DMA3 (DPCR, DICR, MADR,
    // BCR and CHCR). The host advances the shared hardware clock; it does not
    // write the DMA registers or copy sector bytes into RAM.
    constexpr std::array<std::uint32_t, 70U> bios_program{
        0x3C011F80U, // lui   r1, 0x1F80
        0x34211800U, // ori   r1, r1, 0x1800
        0xA0200000U, // sb    r0, 0(r1)   (select CD-ROM index 0)
        0x24020000U, // addiu r2, r0, 0  (minute)
        0xA0220002U, // sb    r2, 2(r1)   (Setloc parameter)
        0x24020002U, // addiu r2, r0, 2  (second)
        0xA0220002U, // sb    r2, 2(r1)
        0x24020016U, // addiu r2, r0, 0x16 (frame 16: ISO PVD)
        0xA0220002U, // sb    r2, 2(r1)
        0x24020002U, // addiu r2, r0, 2  (Setloc)
        0xA0220001U, // sb    r2, 1(r1)  (issue Setloc)
        0x2402001BU, // addiu r2, r0, 0x1B (ReadS)
        0xA0220001U, // sb    r2, 1(r1)  (issue ReadS)
        0x24020080U, // addiu r2, r0, 0x80 (enable data request)
        0xA0220003U, // sb    r2, 3(r1)
        0x3C031F80U, // lui   r3, 0x1F80
        0x346310F0U, // ori   r3, r3, 0x10F0 (DMA DPCR)
        0x3C020765U, // lui   r2, 0x0765
        0x3442C321U, // ori   r2, r2, 0xC321
        0xAC620000U, // sw    r2, 0(r3) (enable DMA3 priority)
        0x3C020088U, // lui   r2, 0x0088 (DICR master + channel 3 enable)
        0xAC620004U, // sw    r2, 4(r3)
        0x2463FF84U, // addiu r3, r3, -124 (I_MASK at 0x1F801074)
        0x24020008U, // addiu r2, r0, 8 (enable DMA3 interrupt line)
        0xAC620000U, // sw    r2, 0(r3) (I_MASK)
        0x3C041F80U, // lui   r4, 0x1F80
        0x348410B0U, // ori   r4, r4, 0x10B0 (DMA3 channel)
        0x24024000U, // addiu r2, r0, 0x4000 (destination)
        0xAC820000U, // sw    r2, 0(r4) (MADR)
        0x24020200U, // addiu r2, r0, 512 (BCR words)
        0xAC820004U, // sw    r2, 4(r4) (BCR)
        0x3C021100U, // lui   r2, 0x1100 (manual, from RAM, start)
        0xAC820008U, // sw    r2, 8(r4) (CHCR)
        0x3C051F80U, // lui   r5, 0x1F80
        0x34A51000U, // ori   r5, r5, 0x1000 (DMA register base)
        0x8CA600B8U, // lw    r6, 0xB8(r5) (observe DMA3 CHCR)
        0x00000000U, // nop   (R3000A load delay)
        0x3C0AA000U, // lui   r10, 0xA000 (KSEG1 RAM, bypass CPU W-buffer)
        0xAD465004U, // sw    r6, 0x5004(r10) (save CHCR uncached)
        0x8CA600F4U, // lw    r6, 0xF4(r5) (observe DICR)
        0x00000000U, // nop   (R3000A load delay)
        0xAD465008U, // sw    r6, 0x5008(r10) (save DICR uncached)
        0x3C071F80U, // lui   r7, 0x1F80
        0x34E71070U, // ori   r7, r7, 0x1070 (I_STAT)
        0x8CE90000U, // lw    r9, 0(r7) (observe pending IRQ3 before ack)
        0x00000000U, // nop   (R3000A load delay)
        0xAD495010U, // sw    r9, 0x5010(r10) (save pre-ack I_STAT uncached)
        0x2408FFF7U, // addiu r8, r0, -9 (clear only IRQ3)
        0xACE80000U, // sw    r8, 0(r7) (guest acknowledges DMA3 IRQ)
        0x8CE90000U, // lw    r9, 0(r7) (read back I_STAT)
        0x00000000U, // nop   (R3000A load delay)
        0xAD49500CU, // sw    r9, 0x500C(r10) (save status uncached)
        // Guest-side full 32-bit PVD root-record extent extraction.
        0x3C068000U, // lui   r6, 0x8000 (cached PVD buffer)
        0x34C64000U, // ori   r6, r6, 0x4000
        0x90C7009EU, // lbu   r7, 0x009E(r6) (extent byte 0)
        0x00000000U, // nop
        0x90C3009FU, // lbu   r3, 0x009F(r6) (extent byte 1)
        0x00000000U, // nop
        0x00031A00U, // sll   r3, r3, 8
        0x00E33825U, // or    r7, r7, r3
        0x90C300A0U, // lbu   r3, 0x00A0(r6) (extent byte 2)
        0x00000000U, // nop
        0x00031C00U, // sll   r3, r3, 16
        0x00E33825U, // or    r7, r7, r3
        0x90C300A1U, // lbu   r3, 0x00A1(r6) (extent byte 3)
        0x00000000U, // nop
        0x00031E00U, // sll   r3, r3, 24
        0x00E33825U, // or    r7, r7, r3
        0x3C09A001U, // lui   r9, 0xA001 (uncached base for 0xA0009000)
        0xAD279000U  // sw    r7, 0x9000(r9) (preserve root LBA outside DMA buffer)
    };
    for (std::size_t instruction = 0U;
         instruction < bios_program.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[instruction * 4U + lane] = static_cast<std::byte>(
                bios_program[instruction] >> (lane * 8U));
        }
    }
    // Synthetic BIOS IRQ2 handler: snapshot Cause, acknowledge DMA3 in
    // I_STAT, restore the previous Status mode bits, then resume the guest
    // store that was interrupted immediately before its own acknowledgement.
    constexpr std::array<std::uint32_t, 11U> bios_irq_handler{
        0x400B6800U, // mfc0  r11, Cause
        0x00000000U, // nop   (R3000A load delay)
        0x3C0AA000U, // lui   r10, 0xA000
        0xAD4B5014U, // sw    r11, 0x5014(r10) (save Cause uncached)
        0x3C071F80U, // lui   r7, 0x1F80
        0x34E71070U, // ori   r7, r7, 0x1070 (I_STAT)
        0x2408FFF7U, // addiu r8, r0, -9 (clear only DMA3 IRQ)
        0xACE80000U, // sw    r8, 0(r7)
        0x42000010U, // rfe   (restore previous interrupt mode)
        0x0BF00030U, // j     0xBFC000C0 (resume guest acknowledgement)
        0x00000000U  // nop   (jump delay slot)
    };
    for (std::size_t instruction = 0U;
         instruction < bios_irq_handler.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[0x180U + instruction * 4U + lane] = static_cast<std::byte>(
                bios_irq_handler[instruction] >> (lane * 8U));
        }
    }
    // The PVD root directory data length is decoded in a separate guest
    // routine beyond the fixed BIOS exception vector. It then jumps to the
    // second root-sector transaction.
    constexpr std::array<std::uint32_t, 20U> bios_root_metadata_program{
        0x3C068000U, // lui r6, 0x8000 (cached PVD buffer)
        0x34C64000U, // ori r6, r6, 0x4000
        0x90C700A6U, // lbu r7, 0x00A6(r6) (root size byte 0)
        0x00000000U, // nop
        0x90C300A7U, // lbu r3, 0x00A7(r6)
        0x00000000U, // nop
        0x00031A00U, // sll r3, r3, 8
        0x00E33825U, // or r7, r7, r3
        0x90C300A8U, // lbu r3, 0x00A8(r6)
        0x00000000U, // nop
        0x00031C00U, // sll r3, r3, 16
        0x00E33825U, // or r7, r7, r3
        0x90C300A9U, // lbu r3, 0x00A9(r6)
        0x00000000U, // nop
        0x00031E00U, // sll r3, r3, 24
        0x00E33825U, // or r7, r7, r3
        0x3C09A001U, // lui r9, 0xA001
        0xAD279004U, // sw r7, 0x9004(r9) (preserve root byte length)
        0x0BF00080U, // j 0xBFC00200 (second root-sector transaction)
        0x00000000U  // nop
    };
    constexpr std::size_t bios_root_metadata_program_offset = 108U;
    for (std::size_t instruction = 0U;
         instruction < bios_root_metadata_program.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_root_metadata_program_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_root_metadata_program[instruction] >> (lane * 8U));
        }
    }

    // Guest program reads the next ISO root-directory sector using the root
    // extent extracted by the first BIOS program from the PVD.
    constexpr std::array<std::uint32_t, 20U> bios_root_directory_program{
        0x3C09A001U, // lui   r9, 0xA001
        0x8D229000U, // lw    r2, 0x9000(r9) (discovered root LBA)
        0x00000000U, // nop (R3000A load delay)
        0x0FF00800U, // jal   0xBFC02000 (full LBA-to-MSF helper)
        0x00000000U, // nop (call delay slot)
        0xA0260002U, // sb    r6, 2(r1) (minute BCD)
        0xA0270002U, // sb    r7, 2(r1) (second BCD)
        0xA0280002U, // sb    r8, 2(r1) (frame BCD)
        0x24020002U, // addiu r2, r0, 2 (Setloc)
        0xA0220001U, // sb    r2, 1(r1)
        0x2402001BU, // addiu r2, r0, 0x1B (ReadS)
        0xA0220001U, // sb    r2, 1(r1)
        0x24020080U, // addiu r2, r0, 0x80 (enable data request)
        0xA0220003U, // sb    r2, 3(r1)
        0x24025000U, // addiu r2, r0, 0x5000 (root directory destination)
        0xAC820000U, // sw    r2, 0(r4) (DMA3 MADR)
        0x24020200U, // addiu r2, r0, 512 (DMA3 BCR words)
        0xAC820004U, // sw    r2, 4(r4)
        0x3C021100U, // lui   r2, 0x1100 (manual, from RAM, start)
        0xAC820008U  // sw    r2, 8(r4) (DMA3 CHCR)
    };
    for (std::size_t instruction = 0U;
         instruction < bios_root_directory_program.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[instruction * 4U + bios_program.size() * 4U + lane] = static_cast<std::byte>(
                bios_root_directory_program[instruction] >> (lane * 8U));
        }
    }
    // The root program ends immediately before the BIOS exception vector.
    // Jump over the reserved vector area before executing the larger guest
    // directory/config parser.
    constexpr std::array<std::uint32_t, 2U> bios_root_to_system_jump_stub{
        0x0BF0006CU, // j 0xBFC001B0 (guest SYSTEM.CNF discovery program)
        0x00000000U  // nop (jump delay slot)
    };
    constexpr std::size_t bios_root_to_system_jump_offset =
        bios_program.size() + bios_root_directory_program.size();
    for (std::size_t instruction = 0U;
         instruction < bios_root_to_system_jump_stub.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_root_to_system_jump_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_root_to_system_jump_stub[instruction] >> (lane * 8U));
        }
    }

    // Read the next logical block of the root directory into the same
    // bounded guest buffer. The fixture places its directory records in this
    // second block, so the guest must follow the PVD extent beyond its first
    // 2048-byte sector before searching for SYSTEM.CNF.
    constexpr std::size_t bios_root_second_block_program_offset = 128U;
    constexpr std::array<std::uint32_t, 21U> bios_root_second_block_program{
        0x3C09A001U, // lui   r9, 0xA001
        0x8D229000U, // lw    r2, 0x9000(r9) (root extent LBA)
        0x00000000U, // nop (R3000A load delay)
        0x24420001U, // addiu r2, r2, 1 (second directory block)
        0x0FF00800U, // jal   0xBFC02000 (LBA-to-MSF helper)
        0x00000000U, // nop (call delay slot)
        0xA0260002U, // sb    r6, 2(r1) (minute BCD)
        0xA0270002U, // sb    r7, 2(r1) (second BCD)
        0xA0280002U, // sb    r8, 2(r1) (frame BCD)
        0x24020002U, // Setloc
        0xA0220001U,
        0x2402001BU, // ReadS
        0xA0220001U,
        0x24020080U, // enable data request
        0xA0220003U,
        0x24025800U, // DMA3 destination (append second root block)
        0xAC820000U,
        0x24020200U, // 512 words
        0xAC820004U,
        0x3C021100U, // manual DMA start
        0xAC820008U
    };
    for (std::size_t instruction = 0U;
         instruction < bios_root_second_block_program.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_root_second_block_program_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_root_second_block_program[instruction] >> (lane * 8U));
        }
    }

    // Fetch the third logical block of the PVD-advertised root extent.
    // The fixture puts SYSTEM.CNF in this block so lookup cannot succeed
    // after only the first two explicit guest transfers.
    constexpr std::size_t bios_root_third_block_program_offset =
        bios_root_second_block_program_offset + bios_root_second_block_program.size();
    constexpr std::array<std::uint32_t, 21U> bios_root_third_block_program{
        0x3C09A001U, // lui   r9, 0xA001
        0x8D229000U, // lw    r2, 0x9000(r9) (root extent LBA)
        0x00000000U, // nop (R3000A load delay)
        0x24420002U, // addiu r2, r2, 2 (third directory block)
        0x0FF00800U, // jal   0xBFC02000 (LBA-to-MSF helper)
        0x00000000U, // nop (call delay slot)
        0xA0260002U, // sb minute BCD
        0xA0270002U, // sb second BCD
        0xA0280002U, // sb frame BCD
        0x24020002U, // Setloc
        0xA0220001U,
        0x2402001BU, // ReadS
        0xA0220001U,
        0x24020080U, // enable data request
        0xA0220003U,
        0x24026000U, // DMA3 destination (append third root block)
        0xAC820000U,
        0x24020200U, // 512 words
        0xAC820004U,
        0x3C021100U, // manual DMA start
        0xAC820008U
    };
    for (std::size_t instruction = 0U;
         instruction < bios_root_third_block_program.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_root_third_block_program_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_root_third_block_program[instruction] >> (lane * 8U));
        }
    }

    // Guest firmware scans the three contiguous root-directory blocks for
    // SYSTEM.CNF;1, skipping zero padding at each logical-block boundary.
    constexpr std::size_t bios_system_cnf_program_offset =
        bios_root_third_block_program_offset + bios_root_third_block_program.size();
    std::vector<std::uint32_t> bios_system_cnf_program;
    const auto emit_system_guest = [&](std::uint32_t instruction) {
        bios_system_cnf_program.push_back(instruction);
    };
    const auto emit_system_branch = [&](std::uint32_t opcode) {
        const auto index = bios_system_cnf_program.size();
        emit_system_guest(opcode);
        return index;
    };
    const auto patch_system_branch = [&](std::size_t index, std::size_t target) {
        const auto displacement = static_cast<std::int32_t>(target) -
            static_cast<std::int32_t>(index + 1U);
        bios_system_cnf_program[index] =
            (bios_system_cnf_program[index] & 0xFFFF0000U) |
            static_cast<std::uint16_t>(displacement);
    };
    const auto system_lbu = [](std::uint32_t rt, std::uint32_t rs,
                                std::uint16_t offset) {
        return 0x90000000U | (rs << 21U) | (rt << 16U) | offset;
    };
    const auto system_addiu = [](std::uint32_t rt, std::uint32_t rs,
                                  std::uint16_t immediate) {
        return 0x24000000U | (rs << 21U) | (rt << 16U) | immediate;
    };
    constexpr std::array<std::uint8_t, 12U> system_cnf_identifier{
        'S','Y','S','T','E','M','.','C','N','F',';','1'};
    emit_system_guest(0x3C068000U); // lui r6, 0x8000 (root directory)
    emit_system_guest(0x34C65000U); // ori r6, r6, 0x5000
    emit_system_guest(0x3C0C8000U); // lui r12, 0x8000 (root buffer base)
    emit_system_guest(0x358C5000U); // ori r12, r12, 0x5000
    emit_system_guest(0x3C09A001U); // lui r9, 0xA001 (compensate signed 0x9004 offset)
    emit_system_guest(0x8D2D9004U); // lw r13, 0x9004(r9) (PVD root byte length)
    emit_system_guest(0U); // R3000A load delay
    emit_system_guest(0x018D6821U); // addu r13, r12, r13 (root extent end)
    const auto system_search_loop = bios_system_cnf_program.size();
    emit_system_guest(0x00CD102BU); // sltu r2, r6, r13 (record pointer < extent end)
    const auto system_pointer_out_of_bounds =
        emit_system_branch(0x10400000U); // beq r2, r0, failure
    emit_system_guest(0U);
    emit_system_guest(system_lbu(2U, 6U, 0U));
    emit_system_guest(0U);
    const auto system_empty_directory = emit_system_branch(0x10400000U);
    emit_system_guest(0U);
    emit_system_guest(0x00C25021U); // addu r10, r6, r2 (record end; preserve DMA base r4)
    emit_system_guest(0x01AA582BU); // sltu r11, r13, r10 (record exceeds extent)
    const auto system_record_out_of_bounds =
        emit_system_branch(0x15600000U); // bne r11, r0, failure
    emit_system_guest(0U);
    emit_system_guest(system_lbu(3U, 6U, 32U));
    emit_system_guest(0U);
    emit_system_guest(system_addiu(8U, 0U, 12U));
    const auto system_wrong_identifier_length =
        emit_system_branch(0x14680000U); // bne r3, r8, advance
    emit_system_guest(0U);
    emit_system_guest(0x2C4B002DU); // matching identifier needs >=45 bytes
    const auto system_record_too_short =
        emit_system_branch(0x15600000U); // bne r11, r0, failure
    emit_system_guest(0U);
    std::vector<std::size_t> system_name_mismatches;
    for (std::size_t i = 0U; i < system_cnf_identifier.size(); ++i) {
        emit_system_guest(system_lbu(2U, 6U,
            static_cast<std::uint16_t>(33U + i)));
        emit_system_guest(0U);
        emit_system_guest(system_addiu(3U, 0U, system_cnf_identifier[i]));
        system_name_mismatches.push_back(
            emit_system_branch(0x14430000U)); // bne r2, r3, advance
        emit_system_guest(0U);
    }

    // Matching SYSTEM.CNF record: decode its extent and request the sector.
    emit_system_guest(system_lbu(2U, 6U, 2U)); emit_system_guest(0U);
    emit_system_guest(system_lbu(3U, 6U, 3U)); emit_system_guest(0U);
    emit_system_guest(0x00031A00U);
    emit_system_guest(0x00431025U);
    emit_system_guest(system_lbu(3U, 6U, 4U)); emit_system_guest(0U);
    emit_system_guest(0x00031C00U);
    emit_system_guest(0x00431025U);
    emit_system_guest(system_lbu(3U, 6U, 5U)); emit_system_guest(0U);
    emit_system_guest(0x00031E00U);
    emit_system_guest(0x00431025U);
    emit_system_guest(0x3C09A000U);
    emit_system_guest(0xAD22501CU); // save discovered SYSTEM.CNF LBA
    emit_system_guest(0x8D22501CU);
    emit_system_guest(0U);
    emit_system_guest(0x0FF00800U); // jal 0xBFC02000 (LBA-to-MSF)
    emit_system_guest(0U);
    emit_system_guest(0xA0260002U);
    emit_system_guest(0xA0270002U);
    emit_system_guest(0xA0280002U);
    emit_system_guest(system_addiu(2U, 0U, 2U)); // Setloc
    emit_system_guest(0xA0220001U);
    emit_system_guest(system_addiu(2U, 0U, 0x1BU)); // ReadS
    emit_system_guest(0xA0220001U);
    emit_system_guest(system_addiu(2U, 0U, 0x80U));
    emit_system_guest(0xA0220003U);
    emit_system_guest(system_addiu(2U, 0U, 0x6800U));
    emit_system_guest(0xAC820000U);
    emit_system_guest(system_addiu(2U, 0U, 512U));
    emit_system_guest(0xAC820004U);
    emit_system_guest(0x3C021100U);
    emit_system_guest(0xAC820008U);
    const auto system_request_done =
        emit_system_branch(0x10000000U); // beq r0, r0, end
    emit_system_guest(0U);

    const auto system_advance_record = bios_system_cnf_program.size();
    emit_system_guest(system_lbu(2U, 6U, 0U));
    emit_system_guest(0U);
    emit_system_guest(0x00C23021U); // addu r6, r6, r2
    const auto system_search_address = 0xBFC00000U +
        static_cast<std::uint32_t>(
            (bios_system_cnf_program_offset + system_search_loop) * 4U);
    emit_system_guest(0x08000000U |
        ((system_search_address >> 2U) & 0x03FFFFFFU));
    emit_system_guest(0U);
    const auto system_skip_empty_block = bios_system_cnf_program.size();
    emit_system_guest(0x00CC1023U); // subu r2, r6, r12 (extent-relative pointer)
    emit_system_guest(system_addiu(2U, 2U, 2048U));
    emit_system_guest(0x00021082U); // srl r2, r2, 11 (round to next block)
    emit_system_guest(0x000210C0U); // sll r2, r2, 11
    emit_system_guest(0x01823021U); // addu r6, r12, r2
    emit_system_guest(0x00CD102BU); // sltu r2, r6, r13 (within root extent?)
    const auto system_more_blocks = emit_system_branch(0x14400000U);
    emit_system_guest(0U);
    const auto system_failure_loop = bios_system_cnf_program.size();
    emit_system_guest(0x1000FFFFU); // beq r0, r0, failure
    emit_system_guest(0U);

    patch_system_branch(system_empty_directory, system_skip_empty_block);
    patch_system_branch(system_pointer_out_of_bounds, system_failure_loop);
    patch_system_branch(system_record_out_of_bounds, system_failure_loop);
    patch_system_branch(system_record_too_short, system_failure_loop);
    patch_system_branch(system_more_blocks, system_search_loop);
    patch_system_branch(system_wrong_identifier_length, system_advance_record);
    for (const auto branch : system_name_mismatches)
        patch_system_branch(branch, system_advance_record);
    patch_system_branch(system_request_done, bios_system_cnf_program.size());
    for (std::size_t instruction = 0U;
         instruction < bios_system_cnf_program.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_system_cnf_program_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_system_cnf_program[instruction] >> (lane * 8U));
        }
    }
    // After SYSTEM.CNF, jump around the fixed BIOS exception vector at
    // 0xBFC00180. The executable program's address moves with the generated
    // SYSTEM.CNF scanner, so encode its jump target from the actual offset.
    const std::size_t bios_executable_jump_offset =
        bios_system_cnf_program_offset + bios_system_cnf_program.size();
    const std::size_t bios_executable_program_offset =
        bios_executable_jump_offset + 20U;
    const std::uint32_t bios_executable_program_address = 0xBFC00000U +
        static_cast<std::uint32_t>(bios_executable_program_offset * 4U);
    const std::array<std::uint32_t, 2U> bios_executable_jump_stub{
        0x08000000U |
            ((bios_executable_program_address >> 2U) & 0x03FFFFFFU),
        0x00000000U
    };
    for (std::size_t instruction = 0U;
         instruction < bios_executable_jump_stub.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_executable_jump_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_executable_jump_stub[instruction] >> (lane * 8U));
        }
    }

    // Guest firmware searches all three contiguous root-directory blocks for
    // the exact thirteen-byte filename parsed from SYSTEM.CNF.
    std::vector<std::uint32_t> bios_executable_program;
    const auto emit_guest = [&](std::uint32_t instruction) {
        bios_executable_program.push_back(instruction);
    };
    const auto emit_branch = [&](std::uint32_t opcode) {
        const auto index = bios_executable_program.size();
        emit_guest(opcode);
        return index;
    };
    const auto patch_guest_branch = [&](std::size_t index, std::size_t target) {
        const auto displacement = static_cast<std::int32_t>(target) -
            static_cast<std::int32_t>(index + 1U);
        bios_executable_program[index] =
            (bios_executable_program[index] & 0xFFFF0000U) |
            static_cast<std::uint16_t>(displacement);
    };
    constexpr auto guest_lbu = [](std::uint32_t rt, std::uint32_t rs,
                                   std::uint16_t offset) {
        return 0x90000000U | (rs << 21U) | (rt << 16U) | offset;
    };
    constexpr auto guest_addiu = [](std::uint32_t rt, std::uint32_t rs,
                                     std::uint16_t immediate) {
        return 0x24000000U | (rs << 21U) | (rt << 16U) | immediate;
    };
    constexpr auto guest_addu = [](std::uint32_t rd, std::uint32_t rs,
                                    std::uint32_t rt) {
        return 0x00000021U | (rs << 21U) | (rt << 16U) | (rd << 11U);
    };
    constexpr auto guest_branch = [](std::uint32_t opcode, std::uint32_t rs,
                                      std::uint32_t rt) {
        return opcode | (rs << 21U) | (rt << 16U);
    };
    constexpr std::uint32_t guest_nop = 0U;

    // Parse the guest-loaded SYSTEM.CNF buffer instead of assuming BOOT
    // starts at byte 14. Search for the complete "BOOT = cdrom:\\" token,
    // then pass the following path to the directory-record matcher.
    emit_guest(0x3C078000U); // lui r7, 0x8000 (SYSTEM.CNF buffer)
    emit_guest(0x34E76800U); // ori r7, r7, 0x6800
    emit_guest(guest_addiu(8U, 0U, 0U)); // byte offset in SYSTEM.CNF
    const auto config_scan_loop = bios_executable_program.size();
    emit_guest(guest_addu(10U, 7U, 8U)); // current candidate
    emit_guest(guest_lbu(2U, 10U, 0U));
    emit_guest(guest_nop);
    emit_guest(guest_addiu(3U, 0U, static_cast<std::uint16_t>('B')));
    std::vector<std::size_t> config_prefix_mismatches{
        emit_branch(guest_branch(0x14000000U, 2U, 3U))};
    emit_guest(guest_nop);
    constexpr std::array<std::uint8_t, 14U> boot_prefix{
        'B','O','O','T',' ','=',' ','c','d','r','o','m',':','\\'};
    for (std::size_t prefix_index = 1U;
         prefix_index < boot_prefix.size(); ++prefix_index) {
        emit_guest(guest_lbu(2U, 10U,
            static_cast<std::uint16_t>(prefix_index)));
        emit_guest(guest_nop);
        emit_guest(guest_addiu(3U, 0U, boot_prefix[prefix_index]));
        config_prefix_mismatches.push_back(
            emit_branch(guest_branch(0x14000000U, 2U, 3U)));
        emit_guest(guest_nop);
    }
    emit_guest(guest_addiu(7U, 10U, 14U)); // pointer to BOOT path
    const auto config_prefix_found = emit_branch(
        guest_branch(0x10000000U, 0U, 0U));
    emit_guest(guest_nop);
    const auto config_scan_advance = bios_executable_program.size();
    emit_guest(guest_addiu(8U, 8U, 1U));
    emit_guest(0x290207F2U); // slti r2, r8, 2034 (leave room for 14-byte token)
    const auto config_scan_again = emit_branch(
        guest_branch(0x14000000U, 2U, 0U));
    emit_guest(guest_nop);
    emit_guest(0x1000FFFFU); // no BOOT token: remain in bounded failure loop
    emit_guest(guest_nop);
    const auto config_scan_done = bios_executable_program.size();
    emit_guest(0x3C068000U); // lui r6, 0x8000 (root directory)
    emit_guest(0x34C65000U); // ori r6, r6, 0x5000
    emit_guest(0x3C0D8000U); // lui r13, 0x8000 (root buffer base)
    emit_guest(0x35AD5000U); // ori r13, r13, 0x5000
    emit_guest(0x3C09A001U); // lui r9, 0xA001 (compensate signed 0x9004 offset)
    emit_guest(0x8D2E9004U); // lw r14, 0x9004(r9) (PVD root byte length)
    emit_guest(guest_nop);
    emit_guest(0x01AE7021U); // addu r14, r13, r14 (root extent end)
    patch_guest_branch(config_prefix_found, config_scan_done);
    patch_guest_branch(config_scan_again, config_scan_loop);
    for (const auto mismatch : config_prefix_mismatches)
        patch_guest_branch(mismatch, config_scan_advance);
    const auto search_loop = bios_executable_program.size();
    emit_guest(0x00CE102BU); // sltu r2, r6, r14 (record pointer < extent end)
    const auto pointer_out_of_bounds = emit_branch(
        guest_branch(0x10000000U, 2U, 0U)); // beq r2, r0, failure
    emit_guest(guest_nop);
    emit_guest(guest_lbu(2U, 6U, 0U)); // current directory record length
    emit_guest(guest_nop);
    const auto empty_directory = emit_branch(
        guest_branch(0x10000000U, 2U, 0U)); // beq r2, r0, skip block
    emit_guest(guest_nop);
    emit_guest(0x00C25021U); // addu r10, r6, r2 (record end; preserve DMA base r4)
    emit_guest(0x01CA582BU); // sltu r11, r14, r10 (record exceeds extent)
    const auto record_out_of_bounds = emit_branch(
        guest_branch(0x14000000U, 11U, 0U)); // bne r11, r0, failure
    emit_guest(guest_nop);
    emit_guest(guest_lbu(3U, 6U, 32U)); // identifier length
    emit_guest(guest_nop);
    emit_guest(guest_addiu(12U, 0U, 13U));
    const auto wrong_identifier_length = emit_branch(
        guest_branch(0x14000000U, 3U, 12U)); // bne r3, r12, advance
    emit_guest(guest_nop);
    emit_guest(0x2C4B002EU); // matching identifier needs >=46 bytes
    const auto record_too_short = emit_branch(
        guest_branch(0x14000000U, 11U, 0U)); // bne r11, r0, failure
    emit_guest(guest_nop);
    emit_guest(guest_addiu(9U, 0U, 0U)); // comparison index
    const auto compare_loop = bios_executable_program.size();
    emit_guest(guest_addu(10U, 6U, 9U));
    emit_guest(guest_addiu(10U, 10U, 33U));
    emit_guest(guest_addu(11U, 7U, 9U));
    emit_guest(guest_lbu(2U, 10U, 0U));
    emit_guest(guest_lbu(3U, 11U, 0U));
    emit_guest(guest_nop);
    const auto different_name = emit_branch(
        guest_branch(0x14000000U, 2U, 3U)); // bne r2, r3, advance
    emit_guest(guest_nop);
    emit_guest(guest_addiu(9U, 9U, 1U));
    emit_guest(0x2922000DU); // slti r2, r9, 13
    const auto compare_again = emit_branch(
        guest_branch(0x14000000U, 2U, 0U)); // bne r2, r0, compare
    emit_guest(guest_nop);

    // Matching record: publish a zero mismatch marker, then decode its
    // little-endian extent and publish the executable LBA.
    emit_guest(0x3C09A000U); // lui r9, 0xA000
    emit_guest(0xAD225024U); // sw r2, 0x5024(r9), r2 is zero after SLTI
    emit_guest(guest_lbu(2U, 6U, 2U)); emit_guest(guest_nop);
    emit_guest(guest_lbu(3U, 6U, 3U)); emit_guest(guest_nop);
    emit_guest(0x00031A00U); // sll r3, r3, 8
    emit_guest(0x00431025U); // or r2, r2, r3
    emit_guest(guest_lbu(3U, 6U, 4U)); emit_guest(guest_nop);
    emit_guest(0x00031C00U); // sll r3, r3, 16
    emit_guest(0x00431025U);
    emit_guest(guest_lbu(3U, 6U, 5U)); emit_guest(guest_nop);
    emit_guest(0x00031E00U); // sll r3, r3, 24
    emit_guest(0x00431025U);
    emit_guest(0x3C09A000U); // lui r9, 0xA000
    emit_guest(0xAD225020U); // sw r2, 0x5020(r9)
    emit_guest(0x8D225020U); // lw r2, 0x5020(r9)
    emit_guest(guest_nop);
    emit_guest(0x0FF00800U); // jal 0xBFC02000 (LBA-to-MSF)
    emit_guest(guest_nop);
    emit_guest(0xA0260002U); // minute BCD
    emit_guest(0xA0270002U); // second BCD
    emit_guest(0xA0280002U); // frame BCD
    emit_guest(guest_addiu(2U, 0U, 2U)); // Setloc
    emit_guest(0xA0220001U);
    emit_guest(guest_addiu(2U, 0U, 0x1BU)); // ReadS
    emit_guest(0xA0220001U);
    emit_guest(guest_addiu(2U, 0U, 0x80U));
    emit_guest(0xA0220003U);
    emit_guest(guest_addiu(2U, 0U, 0x7000U)); // DMA3 destination
    emit_guest(0xAC820000U);
    emit_guest(guest_addiu(2U, 0U, 512U));
    emit_guest(0xAC820004U);
    emit_guest(0x3C021100U);
    emit_guest(0xAC820008U);
    const auto successful_request_done = emit_branch(
        guest_branch(0x10000000U, 0U, 0U)); // beq r0, r0, program end
    emit_guest(guest_nop);

    const auto advance_record = bios_executable_program.size();
    emit_guest(guest_lbu(2U, 6U, 0U));
    emit_guest(guest_nop);
    emit_guest(guest_addu(6U, 6U, 2U));
    const auto restart_search = bios_executable_program.size();
    emit_guest(0x08000000U); // j patched below
    emit_guest(guest_nop);
    bios_executable_program.back() = 0U;
    const auto search_address = 0xBFC00000U +
        static_cast<std::uint32_t>(
            (bios_executable_program_offset + search_loop) * 4U);
    bios_executable_program[restart_search] =
        0x08000000U | ((search_address >> 2U) & 0x03FFFFFFU);
    const auto skip_empty_directory_block = bios_executable_program.size();
    emit_guest(0x00CD1023U); // subu r2, r6, r13 (extent-relative pointer)
    emit_guest(guest_addiu(2U, 2U, 2048U));
    emit_guest(0x00021082U); // srl r2, r2, 11
    emit_guest(0x000210C0U); // sll r2, r2, 11
    emit_guest(0x01A23021U); // addu r6, r13, r2
    emit_guest(0x00CE102BU); // sltu r2, r6, r14
    const auto has_more_directory_blocks = emit_branch(
        guest_branch(0x14000000U, 2U, 0U)); // bne r2, r0, search
    emit_guest(guest_nop);
    const auto failure_loop = bios_executable_program.size();
    patch_guest_branch(pointer_out_of_bounds, failure_loop);
    patch_guest_branch(record_out_of_bounds, failure_loop);
    patch_guest_branch(record_too_short, failure_loop);
    emit_guest(0x1000FFFFU); // beq r0, r0, failure
    emit_guest(guest_nop);

    patch_guest_branch(empty_directory, skip_empty_directory_block);
    patch_guest_branch(has_more_directory_blocks, search_loop);
    patch_guest_branch(wrong_identifier_length, advance_record);
    patch_guest_branch(different_name, advance_record);
    patch_guest_branch(compare_again, compare_loop);
    patch_guest_branch(successful_request_done, bios_executable_program.size());
    for (std::size_t instruction = 0U;
         instruction < bios_executable_program.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_executable_program_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_executable_program[instruction] >> (lane * 8U));
        }
    }

    // The EXE payload starts at file offset 0x800, i.e. the next sector.
    // Read that sector through a second guest Setloc/ReadS + DMA3 transaction.
    constexpr std::array<std::uint32_t, 21U> bios_executable_payload_program{
        // Derive the payload sector as the executable extent plus one.
        0x3C09A000U, // lui   r9, 0xA000
        0x8D225020U, // lw    r2, 0x5020(r9)
        0x00000000U, // nop (R3000A load delay)
        0x24420001U, // addiu r2, r2, 1 (payload sector)
        0x0FF00800U, // jal   0xBFC02000 (full LBA-to-MSF helper)
        0x00000000U, // nop (call delay slot)
        0xA0260002U, // sb    r6, 2(r1) (minute BCD)
        0xA0270002U, // sb    r7, 2(r1) (second BCD)
        0xA0280002U, // sb    r8, 2(r1) (frame BCD)
        0x24020002U, // Setloc
        0xA0220001U,
        0x2402001BU, // ReadS
        0xA0220001U,
        0x24020080U, // enable data request
        0xA0220003U,
        0x24027800U, // DMA3 destination
        0xAC820000U,
        0x24020200U, // 512 words
        0xAC820004U,
        0x3C021100U, // manual DMA start
        0xAC820008U
    };
    const std::size_t bios_executable_payload_offset =
        bios_executable_program_offset + bios_executable_program.size();
    for (std::size_t instruction = 0U;
         instruction < bios_executable_payload_program.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_executable_payload_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_executable_payload_program[instruction] >> (lane * 8U));
        }
    }

    // Guest-side PS-X EXE header handoff. Header fields are in the first
    // sector; the payload sectors are staged contiguously at 0x7800 and
    // 0x8000 by the guest's preceding CD-ROM/DMA3 requests. Copy the complete
    // header-declared payload instead of a fixture-sized handful of words.
    constexpr std::array<std::uint32_t, 59U> bios_executable_handoff_program{
        0x3C068000U, // lui   r6, 0x8000 (cached alias of EXE header buffer)
        0x34C67000U, // ori   r6, r6, 0x7000
        0x8CDC0014U, // lw    r28, 0x14(r6) (GP)
        0x00000000U, // nop (load delay)
        0x8CDD0030U, // lw    r29, 0x30(r6) (stack address)
        0x00000000U, // nop
        0x8CCB0034U, // lw    r11, 0x34(r6) (stack offset)
        0x00000000U, // nop
        0x03ABE821U, // addu  r29, r29, r11 (initial SP)
        0x03A0F021U, // addu  r30, r29, r0 (initial FP)
        // Clear the PS-X EXE BSS range using the header fields, including
        // sizes that are not word-aligned.
        0x8CCE0028U, // lw    r14, 0x28(r6) (BSS address)
        0x00000000U, // nop (R3000A load delay)
        0x8CCF002CU, // lw    r15, 0x2C(r6) (BSS size)
        0x00000000U, // nop
        0x11E00005U, // beq   r15, r0, skip BSS loop
        0x00000000U, // nop (branch delay slot)
        0xA1C00000U, // sb    r0, 0(r14)
        0x25CE0001U, // addiu r14, r14, 1
        0x25EFFFFFU, // addiu r15, r15, -1
        0x15E0FFFCU, // bne   r15, r0, BSS loop
        0x00000000U, // nop (branch delay slot)
        0x3C0D8000U, // lui   r13, 0x8000 (first payload-sector alias)
        0x35AD7800U, // ori   r13, r13, 0x7800
        0x8CCC0018U, // lw    r12, 0x18(r6) (payload destination)
        0x00000000U, // nop
        0x8CCE001CU, // lw    r14, 0x1C(r6) (payload byte length)
        0x00000000U, // nop
        0x000E7082U, // srl   r14, r14, 2 (word count)
        0x11C00009U, // beq   r14, r0, payload copy complete
        0x00000000U, // nop (branch delay slot)
        0x8DA70000U, // lw    r7, 0(r13)
        0x00000000U, // nop (load delay)
        0xAD870000U, // sw    r7, 0(r12)
        0x25AD0004U, // addiu r13, r13, 4
        0x258C0004U, // addiu r12, r12, 4
        0x25CEFFFFU, // addiu r14, r14, -1
        0x15C0FFF9U, // bne   r14, r0, payload copy loop
        0x00000000U, // nop (branch delay slot)
        // Copy the 0-3 trailing payload bytes that do not form a full word.
        0x8CCF001CU, // lw    r15, 0x1C(r6) (payload byte length)
        0x00000000U, // nop (load delay)
        0x31EF0003U, // andi  r15, r15, 3 (remaining bytes)
        0x11E00009U, // beq   r15, r0, write-buffer drain
        0x00000000U, // nop (branch delay slot)
        0x91A70000U, // lbu   r7, 0(r13)
        0x00000000U, // nop (load delay)
        0xA1870000U, // sb    r7, 0(r12)
        0x25AD0001U, // addiu r13, r13, 1
        0x258C0001U, // addiu r12, r12, 1
        0x25EFFFFFU, // addiu r15, r15, -1
        0x15E0FFF9U, // bne   r15, r0, trailing-byte loop
        0x00000000U, // nop (branch delay slot)
        // Let the final queued CPU store retire before jumping to the payload.
        0x00000000U, // nop (write-buffer drain window)
        0x00000000U, // nop
        0x00000000U, // nop
        0x00000000U, // nop
        0x8CCA0010U, // lw    r10, 0x10(r6) (entry point)
        0x00000000U, // nop (load delay)
        0x01400008U, // jr    r10
        0x00000000U  // nop (jump delay slot)
    };
    // Read the following payload sector as a second guest DMA transaction.
    // The marker at payload offset 0xFFC lives in this sector, so the guest
    // path must advance beyond the first 2048 payload bytes.
    constexpr std::array<std::uint32_t, 21U> bios_executable_payload_tail_program{
        0x3C09A000U, // KSEG1 scratch for discovered executable LBA
        0x8D225020U, // load executable LBA
        0x00000000U, // load delay
        0x24420002U, // second payload sector = executable extent + 2
        0x0FF00800U, // LBA-to-MSF
        0x00000000U,
        0xA0260002U, 0xA0270002U, 0xA0280002U,
        0x24020002U, 0xA0220001U, // Setloc
        0x2402001BU, 0xA0220001U, // ReadS
        0x24020080U, 0xA0220003U, // data request
        0x34028000U, 0xAC820000U, // ori r2, r0, 0x8000 (DMA3 destination)
        0x24020200U, 0xAC820004U, // 512 words
        0x3C021100U, 0xAC820008U  // start manual DMA3
    };
    const std::size_t bios_executable_payload_tail_offset =
        bios_executable_payload_offset + bios_executable_payload_program.size();
    for (std::size_t instruction = 0U;
         instruction < bios_executable_payload_tail_program.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_executable_payload_tail_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_executable_payload_tail_program[instruction] >> (lane * 8U));
        }
    }

    constexpr std::array<std::uint32_t, 21U> bios_executable_payload_final_program{
        0x3C09A000U, 0x8D225020U, 0x00000000U, 0x24420003U,
        0x0FF00800U, 0x00000000U, 0xA0260002U, 0xA0270002U, 0xA0280002U,
        0x24020002U, 0xA0220001U, 0x2402001BU, 0xA0220001U,
        0x24020080U, 0xA0220003U, 0x34028800U, 0xAC820000U,
        0x24020200U, 0xAC820004U, 0x3C021100U, 0xAC820008U
    };
    const std::size_t bios_executable_payload_final_offset =
        bios_executable_payload_tail_offset +
        bios_executable_payload_tail_program.size();
    for (std::size_t instruction = 0U;
         instruction < bios_executable_payload_final_program.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_executable_payload_final_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_executable_payload_final_program[instruction] >> (lane * 8U));
        }
    }

    const std::size_t bios_executable_handoff_offset =
        bios_executable_payload_final_offset +
        bios_executable_payload_final_program.size();
    for (std::size_t instruction = 0U;
         instruction < bios_executable_handoff_program.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_executable_handoff_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_executable_handoff_program[instruction] >> (lane * 8U));
        }
    }

    // Shared guest BIOS routine: convert an ISO LBA to BCD minute/second/
    // frame for CD-ROM Setloc. Two R3000A DIVU operations each receive 40
    // guest NOP cycles before MFLO/MFHI consume their results.
    constexpr std::size_t bios_lba_to_msf_offset = 2048U;
    std::vector<std::uint32_t> bios_lba_to_msf_subroutine{
        0x24420096U, // addiu r2, r2, 150 (CD lead-in)
        0x2403004BU, // addiu r3, r0, 75 (frames per second)
        0x0043001BU  // divu  r2, r3
    };
    for (std::size_t cycle = 0U; cycle < 40U; ++cycle)
        bios_lba_to_msf_subroutine.push_back(0x00000000U);
    bios_lba_to_msf_subroutine.push_back(0x00001012U); // mflo r2 (total seconds)
    bios_lba_to_msf_subroutine.push_back(0x00004010U); // mfhi r8 (frame)
    bios_lba_to_msf_subroutine.push_back(0x2403003CU); // addiu r3, r0, 60
    bios_lba_to_msf_subroutine.push_back(0x0043001BU); // divu r2, r3
    for (std::size_t cycle = 0U; cycle < 40U; ++cycle)
        bios_lba_to_msf_subroutine.push_back(0x00000000U);
    bios_lba_to_msf_subroutine.push_back(0x00003012U); // mflo r6 (minute)
    bios_lba_to_msf_subroutine.push_back(0x00003810U); // mfhi r7 (second)
    bios_lba_to_msf_subroutine.insert(bios_lba_to_msf_subroutine.end(), {
        0x3C09BFC0U, 0x35291000U, 0x01264821U, 0x91260000U, 0x00000000U,
        0x3C09BFC0U, 0x35291000U, 0x01274821U, 0x91270000U, 0x00000000U,
        0x3C09BFC0U, 0x35291000U, 0x01284821U, 0x91280000U, 0x00000000U,
        0x03E00008U, 0x00000000U
    });
    for (std::size_t instruction = 0U;
         instruction < bios_lba_to_msf_subroutine.size(); ++instruction) {
        for (std::size_t lane = 0U; lane < 4U; ++lane) {
            bios[(bios_lba_to_msf_offset + instruction) * 4U + lane] =
                static_cast<std::byte>(
                    bios_lba_to_msf_subroutine[instruction] >> (lane * 8U));
        }
    }

    const std::array<std::byte, 16U> invalid_bios{};
    if (!machine.load_bios_rom(bios) ||
        machine.load_bios_rom(invalid_bios) || !machine.bios_loaded() ||
        machine.insert_disc(cue_path) !=
            nemesis::mips::PsxBootMachineMediaError::none ||
        !machine.disc_loaded() ||
        machine.insert_disc(root / "missing.cue") !=
            nemesis::mips::PsxBootMachineMediaError::cue_open_failed ||
        !machine.disc_loaded() ||
        machine.reset_for_bios_boot() !=
            nemesis::mips::PsxBootMachineMediaError::none ||
        machine.cpu().pc() != nemesis::mips::CpuState::psx_bios_entry_address)
        return fail(__LINE__);
    // Execute only the setup portion before device time advances. The
    // completion/IRQ-observation instructions must run after DMA3 finishes.
    constexpr std::size_t bios_setup_instruction_count = 33U;
    for (std::size_t instruction = 0U;
         instruction < bios_setup_instruction_count; ++instruction) {
        const auto step = machine.step();
        if (step != nemesis::mips::StepResult::executed) {
            return fail(__LINE__);
        }
    }
    std::uint8_t cdrom_response = 0xFFU;
    const auto cdrom_base = nemesis::mips::CdromController::base_address;
    for (std::size_t response = 0U; response < 2U; ++response) {
        if (machine.bus().read8(cdrom_base + 1U, cdrom_response) !=
            nemesis::mips::MemoryAccess::success)
            return fail(__LINE__);
    }
    machine.bus().advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles +
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    // Resume guest firmware after the host advances device time. The guest
    // reads DMA3 completion state and acknowledges only IRQ3 through I_STAT.
    for (std::size_t instruction = 33U; instruction < 48U; ++instruction) {
        const auto step = machine.step();
        if (step != nemesis::mips::StepResult::executed) return fail(__LINE__);
    }
    // Enable CPU delivery only after DMA3 has latched its interrupt. The
    // guest BIOS handler must observe Cause.IP2 and acknowledge I_STAT itself.
    machine.cpu().write_cop0(nemesis::mips::cop0_status,
        nemesis::mips::CpuState::psx_reset_status_bev | 1U | (1U << 10U));
    if (machine.step() != nemesis::mips::StepResult::exception_taken ||
        machine.cpu().read_cop0(nemesis::mips::cop0_epc) != 0xBFC000C0U ||
        (machine.cpu().read_cop0(nemesis::mips::cop0_cause) & (1U << 10U)) == 0U ||
        machine.cpu().pc() != 0xBFC00180U)
        return fail(__LINE__);
    for (std::size_t instruction = 0U;
         instruction < bios_irq_handler.size(); ++instruction) {
        if (machine.step() != nemesis::mips::StepResult::executed) return fail(__LINE__);
    }
    if (machine.cpu().pc() != 0xBFC000C0U) return fail(__LINE__);
    for (std::size_t instruction = 48U;
         instruction < bios_program.size(); ++instruction) {
        if (machine.step() != nemesis::mips::StepResult::executed) return fail(__LINE__);
    }
    std::uint32_t guest_root_directory_lba = 0U;
    if (machine.bus().read32(0x00009000U, guest_root_directory_lba) !=
            nemesis::mips::MemoryAccess::success ||
        guest_root_directory_lba != 4200U)
        return fail(__LINE__);
    for (std::size_t word_index = 0U; word_index < 512U; ++word_index) {
        std::uint32_t actual = 0U;
        const auto offset = word_index * 4U;
        const auto& expected = fixture.sectors[16U];
        const auto expected_word =
            static_cast<std::uint32_t>(expected[offset]) |
            (static_cast<std::uint32_t>(expected[offset + 1U]) << 8U) |
            (static_cast<std::uint32_t>(expected[offset + 2U]) << 16U) |
            (static_cast<std::uint32_t>(expected[offset + 3U]) << 24U);
        if (machine.bus().read32(
                0x00004000U + static_cast<std::uint32_t>(offset), actual) !=
                nemesis::mips::MemoryAccess::success || actual != expected_word) {
            return fail(__LINE__);
        }
    }
    std::uint32_t dma_control = 0U;
    std::uint32_t dma_interrupt = 0U;
    if (machine.bus().read32(0x1F8010B8U, dma_control) !=
            nemesis::mips::MemoryAccess::success ||
        machine.bus().read32(0x1F8010F4U, dma_interrupt) !=
            nemesis::mips::MemoryAccess::success ||
        (dma_control & (1U << 24U)) != 0U ||
        (dma_interrupt & ((1U << 27U) | (1U << 31U))) !=
            ((1U << 27U) | (1U << 31U)) ||
        (machine.bus().interrupts().status() & (1U << 3U)) != 0U) {
        return fail(__LINE__);
    }
    std::uint32_t guest_chcr = 0U;
    std::uint32_t guest_dicr = 0U;
    std::uint32_t guest_i_stat_before_ack = 0U;
    std::uint32_t guest_i_stat_after_ack = 0xFFFFFFFFU;
    std::uint32_t guest_cause = 0U;
    if (machine.bus().read32(0x00005004U, guest_chcr) !=
            nemesis::mips::MemoryAccess::success ||
        machine.bus().read32(0x00005008U, guest_dicr) !=
            nemesis::mips::MemoryAccess::success ||
        machine.bus().read32(0x00005010U, guest_i_stat_before_ack) !=
            nemesis::mips::MemoryAccess::success ||
        machine.bus().read32(0x0000500CU, guest_i_stat_after_ack) !=
            nemesis::mips::MemoryAccess::success ||
        machine.bus().read32(0x00005014U, guest_cause) !=
            nemesis::mips::MemoryAccess::success ||
        (guest_chcr & (1U << 24U)) != 0U ||
        (guest_dicr & ((1U << 27U) | (1U << 31U))) !=
            ((1U << 27U) | (1U << 31U)) ||
        (guest_i_stat_before_ack & (1U << 3U)) == 0U ||
        guest_i_stat_after_ack != 0U ||
        (guest_cause & (1U << 10U)) == 0U ||
        (guest_cause & 0x7CU) != 0U ||
        (machine.bus().interrupts().status() & (1U << 3U)) != 0U) {
        return fail(__LINE__);
    }
    // Execute the second guest-side sector request. The host only drains
    // command responses and advances device time; all Setloc, ReadS and DMA3
    // programming above was performed by the synthetic BIOS guest.
    constexpr std::uint32_t bios_root_program_end_pc =
        0xBFC00000U +
        static_cast<std::uint32_t>(
            (bios_program.size() + bios_root_directory_program.size()) * 4U);
    if (!run_guest_program_until_pc(bios_root_program_end_pc, 512U))
        return fail(__LINE__);
    for (std::size_t response = 0U; response < 2U; ++response) {
        if (machine.bus().read8(cdrom_base + 1U, cdrom_response) !=
            nemesis::mips::MemoryAccess::success) {
            std::fprintf(stderr, "[BOOT] root response read %zu failed\\n", response);
            return fail(__LINE__);
        }
    }
    machine.bus().advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles +
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (std::size_t word_index = 0U; word_index < 512U; ++word_index) {
        std::uint32_t actual = 0U;
        const auto offset = word_index * 4U;
        const auto& expected = fixture.sectors[4200U];
        const auto expected_word =
            static_cast<std::uint32_t>(expected[offset]) |
            (static_cast<std::uint32_t>(expected[offset + 1U]) << 8U) |
            (static_cast<std::uint32_t>(expected[offset + 2U]) << 16U) |
            (static_cast<std::uint32_t>(expected[offset + 3U]) << 24U);
        if (machine.bus().read32(
                0x00005000U + static_cast<std::uint32_t>(offset), actual) !=
                nemesis::mips::MemoryAccess::success || actual != expected_word) {
            std::fprintf(stderr, "[BOOT] root DMA mismatch word=%zu actual=%08X expected=%08X\\n",
                word_index, actual, expected_word);
            return fail(__LINE__);
        }
    }

    // The guest jumps over the fixed BIOS exception vector before parsing
    // the root directory record and requesting SYSTEM.CNF.
    for (std::size_t instruction = 0U;
         instruction < bios_root_to_system_jump_stub.size(); ++instruction) {
        if (machine.step() != nemesis::mips::StepResult::executed)
            return fail(__LINE__);
    }
    if (machine.cpu().pc() != 0xBFC001B0U) return fail(__LINE__);

    // Fetch and validate the second root-directory logical block using only
    // guest-issued Setloc/ReadS and DMA3 register writes.
    const std::uint32_t bios_root_second_block_end_pc =
        0xBFC00000U + static_cast<std::uint32_t>(
            (bios_root_second_block_program_offset +
             bios_root_second_block_program.size()) * 4U);
    if (!run_guest_program_until_pc(bios_root_second_block_end_pc, 1000U))
        return fail(__LINE__);
    std::uint32_t guest_root_directory_size = 0U;
    if (machine.bus().read32(0x00009004U, guest_root_directory_size) !=
            nemesis::mips::MemoryAccess::success ||
        guest_root_directory_size != 5000U)
        return fail(__LINE__);
    for (std::size_t response = 0U; response < 2U; ++response) {
        if (machine.bus().read8(cdrom_base + 1U, cdrom_response) !=
            nemesis::mips::MemoryAccess::success)
            return fail(__LINE__);
    }
    machine.bus().advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles +
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (std::size_t word_index = 0U; word_index < 512U; ++word_index) {
        std::uint32_t actual = 0U;
        const auto offset = word_index * 4U;
        const auto& expected = fixture.sectors[4201U];
        const auto expected_word =
            static_cast<std::uint32_t>(expected[offset]) |
            (static_cast<std::uint32_t>(expected[offset + 1U]) << 8U) |
            (static_cast<std::uint32_t>(expected[offset + 2U]) << 16U) |
            (static_cast<std::uint32_t>(expected[offset + 3U]) << 24U);
        if (machine.bus().read32(
                0x00005800U + static_cast<std::uint32_t>(offset), actual) !=
                nemesis::mips::MemoryAccess::success || actual != expected_word)
            return fail(__LINE__);
    }

    // Fetch and verify the third root-directory block using guest CD-ROM
    // commands and DMA3. SYSTEM.CNF is intentionally absent from blocks 0/1.
    const std::uint32_t bios_root_third_block_end_pc =
        0xBFC00000U + static_cast<std::uint32_t>(
            (bios_root_third_block_program_offset +
             bios_root_third_block_program.size()) * 4U);
    if (!run_guest_program_until_pc(bios_root_third_block_end_pc, 512U))
        return fail(__LINE__);
    for (std::size_t response = 0U; response < 2U; ++response) {
        if (machine.bus().read8(cdrom_base + 1U, cdrom_response) !=
            nemesis::mips::MemoryAccess::success)
            return fail(__LINE__);
    }
    machine.bus().advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles +
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (std::size_t word_index = 0U; word_index < 512U; ++word_index) {
        std::uint32_t actual = 0U;
        const auto offset = word_index * 4U;
        const auto& expected = fixture.sectors[4202U];
        const auto expected_word =
            static_cast<std::uint32_t>(expected[offset]) |
            (static_cast<std::uint32_t>(expected[offset + 1U]) << 8U) |
            (static_cast<std::uint32_t>(expected[offset + 2U]) << 16U) |
            (static_cast<std::uint32_t>(expected[offset + 3U]) << 24U);
        if (machine.bus().read32(
                0x00006000U + static_cast<std::uint32_t>(offset), actual) !=
                nemesis::mips::MemoryAccess::success || actual != expected_word)
            return fail(__LINE__);
    }

    // The guest now finds SYSTEM.CNF by its root-directory identifier and
    // requests its discovered extent without host-side LBA selection.
    const std::uint32_t bios_system_cnf_program_end_pc =
        0xBFC00000U +
        static_cast<std::uint32_t>(
            (bios_system_cnf_program_offset + bios_system_cnf_program.size()) * 4U);
    if (!run_guest_program_until_pc(bios_system_cnf_program_end_pc, 100000U))
        return fail(__LINE__);
    std::uint32_t guest_system_cnf_lba = 0U;
    if (machine.bus().read32(0x0000501CU, guest_system_cnf_lba) !=
            nemesis::mips::MemoryAccess::success ||
        guest_system_cnf_lba != 4203U) {
        std::fprintf(stderr, "[BOOT] guest SYSTEM.CNF LBA=%u\\n",
            guest_system_cnf_lba);
        return fail(__LINE__);
    }
    for (std::size_t response = 0U; response < 2U; ++response) {
        if (machine.bus().read8(cdrom_base + 1U, cdrom_response) !=
            nemesis::mips::MemoryAccess::success) {
            std::fprintf(stderr, "[BOOT] SYSTEM.CNF response read %zu failed\\n", response);
            return fail(__LINE__);
        }
    }
    machine.bus().advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles +
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (std::size_t word_index = 0U; word_index < 512U; ++word_index) {
        std::uint32_t actual = 0U;
        const auto offset = word_index * 4U;
        const auto& expected = fixture.sectors[4203U];
        const auto expected_word =
            static_cast<std::uint32_t>(expected[offset]) |
            (static_cast<std::uint32_t>(expected[offset + 1U]) << 8U) |
            (static_cast<std::uint32_t>(expected[offset + 2U]) << 16U) |
            (static_cast<std::uint32_t>(expected[offset + 3U]) << 24U);
        if (machine.bus().read32(
                0x00006800U + static_cast<std::uint32_t>(offset), actual) !=
                nemesis::mips::MemoryAccess::success || actual != expected_word) {
            std::fprintf(stderr, "[BOOT] SYSTEM.CNF DMA mismatch word=%zu actual=%08X expected=%08X\\n",
                word_index, actual, expected_word);
            return fail(__LINE__);
        }
    }

    // Follow the guest jump around the BIOS exception-vector handler.
    for (std::size_t instruction = 0U;
         instruction < bios_executable_jump_stub.size(); ++instruction) {
        const auto result = machine.step();
        if (result != nemesis::mips::StepResult::executed) {
            std::fprintf(stderr, "[BOOT] jump stub step %zu result=%u pc=%08X\\n",
                instruction, static_cast<unsigned>(result), machine.cpu().pc());
            return fail(__LINE__);
        }
    }
    if (machine.cpu().pc() != bios_executable_program_address) {
        std::fprintf(stderr, "[BOOT] jump target pc=%08X expected=%08X\\n",
            machine.cpu().pc(), bios_executable_program_address);
        return fail(__LINE__);
    }
    const std::uint32_t bios_executable_program_end_pc =
        0xBFC00000U +
        static_cast<std::uint32_t>(
            (bios_executable_program_offset + bios_executable_program.size()) * 4U);
    if (!run_guest_program_until_pc(bios_executable_program_end_pc, 100000U))
        return fail(__LINE__);
    std::uint32_t guest_boot_filename_match = 1U;
    std::uint32_t guest_executable_lba = 0U;
    if (machine.bus().read32(0x00005024U, guest_boot_filename_match) !=
            nemesis::mips::MemoryAccess::success ||
        guest_boot_filename_match != 0U ||
        machine.bus().read32(0x00005020U, guest_executable_lba) !=
            nemesis::mips::MemoryAccess::success ||
        guest_executable_lba != 4204U) {
        std::fprintf(stderr, "[BOOT] BOOT filename mismatch=%08X EXE LBA=%u\\n",
            guest_boot_filename_match, guest_executable_lba);
        return fail(__LINE__);
    }
    for (std::size_t response = 0U; response < 2U; ++response) {
        if (machine.bus().read8(cdrom_base + 1U, cdrom_response) !=
            nemesis::mips::MemoryAccess::success) {
            std::fprintf(stderr, "[BOOT] EXE request response read %zu failed\\n", response);
            return fail(__LINE__);
        }
    }
    machine.bus().advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles +
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (std::size_t word_index = 0U; word_index < 512U; ++word_index) {
        std::uint32_t actual = 0U;
        const auto offset = word_index * 4U;
        const auto& expected = fixture.sectors[4204U];
        const auto expected_word =
            static_cast<std::uint32_t>(expected[offset]) |
            (static_cast<std::uint32_t>(expected[offset + 1U]) << 8U) |
            (static_cast<std::uint32_t>(expected[offset + 2U]) << 16U) |
            (static_cast<std::uint32_t>(expected[offset + 3U]) << 24U);
        if (machine.bus().read32(
                0x00007000U + static_cast<std::uint32_t>(offset), actual) !=
                nemesis::mips::MemoryAccess::success || actual != expected_word) {
            std::fprintf(stderr, "[BOOT] EXE DMA mismatch word=%zu actual=%08X expected=%08X\\n",
                word_index, actual, expected_word);
            return fail(__LINE__);
        }
    }

    // Request the second EXE sector containing the payload at file offset
    // 0x800. The host only advances device time; the guest programs DMA3.
    const std::uint32_t bios_executable_payload_program_end_pc =
        0xBFC00000U +
        static_cast<std::uint32_t>(
            (bios_executable_payload_offset +
             bios_executable_payload_program.size()) * 4U);
    if (!run_guest_program_until_pc(bios_executable_payload_program_end_pc, 512U))
        return fail(__LINE__);
    for (std::size_t response = 0U; response < 2U; ++response) {
        if (machine.bus().read8(cdrom_base + 1U, cdrom_response) !=
            nemesis::mips::MemoryAccess::success) {
            std::fprintf(stderr, "[BOOT] EXE payload response read %zu failed\\n", response);
            return fail(__LINE__);
        }
    }
    machine.bus().advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles +
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (std::size_t word_index = 0U; word_index < 512U; ++word_index) {
        std::uint32_t actual = 0U;
        const auto offset = word_index * 4U;
        const auto& expected = fixture.sectors[4205U];
        const auto expected_word =
            static_cast<std::uint32_t>(expected[offset]) |
            (static_cast<std::uint32_t>(expected[offset + 1U]) << 8U) |
            (static_cast<std::uint32_t>(expected[offset + 2U]) << 16U) |
            (static_cast<std::uint32_t>(expected[offset + 3U]) << 24U);
        if (machine.bus().read32(
                0x00007800U + static_cast<std::uint32_t>(offset), actual) !=
                nemesis::mips::MemoryAccess::success || actual != expected_word) {
            std::fprintf(stderr, "[BOOT] EXE payload DMA mismatch word=%zu actual=%08X expected=%08X\\n",
                word_index, actual, expected_word);
            return fail(__LINE__);
        }
    }

    // Fetch the next 2048-byte payload block through guest Setloc/ReadS
    // and DMA3. This contains the fixture's final payload marker.
    const std::uint32_t bios_executable_payload_tail_end_pc =
        0xBFC00000U +
        static_cast<std::uint32_t>(
            (bios_executable_payload_tail_offset +
             bios_executable_payload_tail_program.size()) * 4U);
    if (!run_guest_program_until_pc(
            bios_executable_payload_tail_end_pc, 512U))
        return fail(__LINE__);
    for (std::size_t response = 0U; response < 2U; ++response) {
        if (machine.bus().read8(cdrom_base + 1U, cdrom_response) !=
            nemesis::mips::MemoryAccess::success)
            return fail(__LINE__);
    }
    machine.bus().advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles +
        513U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (std::size_t word_index = 0U; word_index < 512U; ++word_index) {
        std::uint32_t actual = 0U;
        const auto offset = word_index * 4U;
        const auto& expected = fixture.sectors[4206U];
        const auto expected_word =
            static_cast<std::uint32_t>(expected[offset]) |
            (static_cast<std::uint32_t>(expected[offset + 1U]) << 8U) |
            (static_cast<std::uint32_t>(expected[offset + 2U]) << 16U) |
            (static_cast<std::uint32_t>(expected[offset + 3U]) << 24U);
        if (machine.bus().read32(
                0x00008000U + static_cast<std::uint32_t>(offset), actual) !=
                nemesis::mips::MemoryAccess::success || actual != expected_word) {
            std::fprintf(stderr,
                "[BOOT] EXE payload tail DMA mismatch word=%zu actual=%08X expected=%08X\\n",
                word_index, actual, expected_word);
            return fail(__LINE__);
        }
    }
    const std::uint32_t bios_executable_payload_final_end_pc =
        0xBFC00000U +
        static_cast<std::uint32_t>(
            (bios_executable_payload_final_offset +
             bios_executable_payload_final_program.size()) * 4U);
    if (!run_guest_program_until_pc(bios_executable_payload_final_end_pc, 512U))
        return fail(__LINE__);
    for (std::size_t response = 0U; response < 2U; ++response) {
        if (machine.bus().read8(cdrom_base + 1U, cdrom_response) !=
            nemesis::mips::MemoryAccess::success)
            return fail(__LINE__);
    }
    machine.bus().advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles +
        513U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (std::size_t word_index = 0U; word_index < 512U; ++word_index) {
        std::uint32_t actual = 0U;
        const auto offset = word_index * 4U;
        const auto& expected = fixture.sectors[4207U];
        const auto expected_word =
            static_cast<std::uint32_t>(expected[offset]) |
            (static_cast<std::uint32_t>(expected[offset + 1U]) << 8U) |
            (static_cast<std::uint32_t>(expected[offset + 2U]) << 16U) |
            (static_cast<std::uint32_t>(expected[offset + 3U]) << 24U);
        if (machine.bus().read32(
                0x00008800U + static_cast<std::uint32_t>(offset), actual) !=
                nemesis::mips::MemoryAccess::success || actual != expected_word)
            return fail(__LINE__);
    }

    std::uint32_t guest_tail_marker = 0U;
    if (machine.bus().read32(0x00008FF8U, guest_tail_marker) !=
            nemesis::mips::MemoryAccess::success ||
        guest_tail_marker != 0xC0DEC0DEU)
        return fail(__LINE__);

    // Poison the advertised BSS range before guest firmware processes the
    // EXE header. A successful handoff must clear it from the header fields.
    if (machine.bus().write32(0x80012000U, 0xDEADBEEFU) !=
            nemesis::mips::MemoryAccess::success ||
        machine.bus().write32(0x80012004U, 0xDEADBEEFU) !=
            nemesis::mips::MemoryAccess::success)
        return fail(__LINE__);

    // Execute the synthetic firmware's guest-side EXE setup, BSS clearing,
    // payload copy and jump. The host does not call the host EXE loader.
    for (std::size_t instruction = 0U;
         instruction < bios_executable_handoff_program.size() + 0x1000U * 4U + 128U &&
             machine.cpu().pc() != 0x80010000U; ++instruction) {
        const auto result = machine.step();
        if (result == nemesis::mips::StepResult::waiting) continue;
        if (result != nemesis::mips::StepResult::executed) {
            std::fprintf(stderr,
                "EXE guest handoff failed at instruction %zu: result=%u pc=%08X\\n",
                instruction, static_cast<unsigned>(result), machine.cpu().pc());
            return fail(__LINE__);
        }
    }
    std::uint32_t guest_bss_after_handoff = 0xFFFFFFFFU;
    std::uint32_t guest_bss_tail_after_handoff = 0xFFFFFFFFU;
    if (machine.bus().read32(0x80012000U, guest_bss_after_handoff) !=
            nemesis::mips::MemoryAccess::success || guest_bss_after_handoff != 0U ||
        machine.bus().read32(0x80012004U, guest_bss_tail_after_handoff) !=
            nemesis::mips::MemoryAccess::success ||
        guest_bss_tail_after_handoff != 0xDEAD0000U ||
        machine.cpu().pc() != 0x80010000U ||
        machine.cpu().read_gpr(28U) != 0x12345678U ||
        machine.cpu().read_gpr(29U) != 0x801F1000U ||
        machine.cpu().read_gpr(30U) != 0x801F1000U) {
        std::uint32_t stack_offset_word = 0U;
        std::uint32_t bss_first_debug = 0U;
        std::uint32_t bss_tail_debug = 0U;
        (void)machine.bus().read32(0x00007034U, stack_offset_word);
        (void)machine.bus().read32(0x80012000U, bss_first_debug);
        (void)machine.bus().read32(0x80012004U, bss_tail_debug);
        std::fprintf(stderr,
            "EXE guest header state: pc=%08X gp=%08X sp=%08X fp=%08X r11=%08X header_sp_offset=%08X r14=%08X r15=%08X bss0=%08X bss1=%08X\\n",
            machine.cpu().pc(), machine.cpu().read_gpr(28U),
            machine.cpu().read_gpr(29U), machine.cpu().read_gpr(30U),
            machine.cpu().read_gpr(11U), stack_offset_word,
            machine.cpu().read_gpr(14U), machine.cpu().read_gpr(15U),
            bss_first_debug, bss_tail_debug);
        return fail(__LINE__);
    }
    std::array<nemesis::mips::StepResult, 6U> entry_results{};
    for (auto& result : entry_results) result = machine.step();
    std::uint32_t loaded_payload_tail_marker = 0U;
    if (machine.bus().read32(0x000117F8U, loaded_payload_tail_marker) !=
            nemesis::mips::MemoryAccess::success ||
        loaded_payload_tail_marker != 0xC0DEC0DEU) {
        std::uint32_t staged_payload_tail = 0U;
        (void)machine.bus().read32(0x00008FF8U, staged_payload_tail);
        std::fprintf(stderr,
            "[BOOT] full guest payload copy marker=%08X staged=%08X pc=%08X src=%08X dst=%08X count=%08X last=%08X\\n",
            loaded_payload_tail_marker, staged_payload_tail, machine.cpu().pc(),
            machine.cpu().read_gpr(13U), machine.cpu().read_gpr(12U),
            machine.cpu().read_gpr(14U), machine.cpu().read_gpr(7U));
        return fail(__LINE__);
    }
    constexpr std::array<std::uint8_t, 3U> expected_payload_tail_bytes{
        0xA1U, 0xB2U, 0xC3U};
    for (std::size_t i = 0U; i < expected_payload_tail_bytes.size(); ++i) {
        std::uint8_t actual = 0U;
        if (machine.bus().read8(
                0x000117FCU + static_cast<std::uint32_t>(i), actual) !=
                nemesis::mips::MemoryAccess::success ||
            actual != expected_payload_tail_bytes[i])
            return fail(__LINE__);
    }
    std::uint32_t loaded_payload_first = 0U;
    std::uint32_t loaded_payload_second = 0U;
    if (machine.bus().read32(0x00010000U, loaded_payload_first) !=
            nemesis::mips::MemoryAccess::success ||
        machine.bus().read32(0x00010004U, loaded_payload_second) !=
            nemesis::mips::MemoryAccess::success ||
        loaded_payload_first != 0x2408002AU ||
        loaded_payload_second != 0x25090001U) {
        std::fprintf(stderr, "EXE guest payload: first=%08X second=%08X\\n",
            loaded_payload_first, loaded_payload_second);
        return fail(__LINE__);
    }
    std::array<std::uint32_t, 3U> extra_payload_words{};
    for (std::size_t word = 0U; word < extra_payload_words.size(); ++word) {
        if (machine.bus().read32(0x00010008U +
                static_cast<std::uint32_t>(word * 4U), extra_payload_words[word]) !=
                nemesis::mips::MemoryAccess::success) {
            std::fprintf(stderr, "[BOOT] extra payload read failed word=%zu\\n", word);
            return fail(__LINE__);
        }
    }
    if (extra_payload_words != std::array<std::uint32_t, 3U>{
            0x3C0AA002U, 0x240B5A5AU, 0xAD4B0000U}) {
        std::fprintf(stderr, "[BOOT] extra payload mismatch=%08X,%08X,%08X\\n",
            extra_payload_words[0], extra_payload_words[1], extra_payload_words[2]);
        return fail(__LINE__);
    }
    std::uint32_t completion_marker = 0U;
    if (std::any_of(entry_results.begin(), entry_results.end(),
            [](auto result) { return result != nemesis::mips::StepResult::executed; }) ||
        machine.cpu().read_gpr(8U) != 42U ||
        machine.cpu().read_gpr(9U) != 43U ||
        machine.cpu().pc() != 0x80010018U ||
        machine.bus().read32(0x00020000U, completion_marker) !=
            nemesis::mips::MemoryAccess::success || completion_marker != 0x00005A5AU) {
        std::fprintf(stderr,
            "EXE guest entry: steps=%u,%u,%u,%u,%u,%u r8=%08X r9=%08X pc=%08X marker=%08X\\n",
            static_cast<unsigned>(entry_results[0]),
            static_cast<unsigned>(entry_results[1]),
            static_cast<unsigned>(entry_results[2]),
            static_cast<unsigned>(entry_results[3]),
            static_cast<unsigned>(entry_results[4]),
            static_cast<unsigned>(entry_results[5]), machine.cpu().read_gpr(8U),
            machine.cpu().read_gpr(9U), machine.cpu().pc(), completion_marker);
        return fail(__LINE__);
    }

    machine.eject_disc();
    std::array<std::uint8_t, 2048U> ejected_directory_scratch{};
    std::array<std::uint8_t, 128U> ejected_config_scratch{};
    std::array<std::byte, 8192U> ejected_executable_scratch{};
    if (machine.load_disc_executable(
            1U, ejected_directory_scratch, ejected_config_scratch,
            ejected_executable_scratch).error !=
            nemesis::mips::PsxDiscBootError::disc_not_loaded)
        return fail(__LINE__);
    if (machine.disc_loaded() ||
        machine.reset_for_bios_boot() !=
            nemesis::mips::PsxBootMachineMediaError::none) {
        std::fprintf(stderr, "[BOOT] eject/reset transaction failed\\n");
        return fail(__LINE__);
    }
    machine.unload_bios_rom();
    if (machine.bios_loaded() ||
        machine.reset_for_bios_boot() !=
            nemesis::mips::PsxBootMachineMediaError::bios_not_loaded)
        return fail(__LINE__);

    auto opened = nemesis::disc::DiscImage::open(cue_path);
    if (!opened) return fail(__LINE__);
    nemesis::disc::DiscImageTrackSource source(opened.image);
    nemesis::mips::PsxBus bus{};
    nemesis::mips::CpuState state{};
    std::array<std::uint8_t, 2048U> directory_scratch{};
    std::array<std::uint8_t, 128U> config_scratch{};
    std::array<std::byte, 8192U> executable_scratch{};
    const auto result = nemesis::mips::load_psx_exe_from_disc(
        source, 1U, state, bus, directory_scratch, config_scratch,
        executable_scratch);
    std::uint32_t final_payload_word = 0U;
    if (!(result && result.executable_size == executable.size() &&
        state.pc() == 0x80010000U &&
        state.read_gpr(28U) == 0x12345678U &&
        bus.read32(0x800117F8U, final_payload_word) ==
            nemesis::mips::MemoryAccess::success &&
        final_payload_word == 0xC0DEC0DEU &&
        nemesis::mips::step_instruction(state, bus) ==
            nemesis::mips::StepResult::executed &&
        state.read_gpr(8U) == 42U))
        return fail(__LINE__);

    // Exercise the real CUE/BIN adapter with both a multi-sector SYSTEM.CNF
    // and a nested BOOT executable. Unlike the synthetic sector-source test,
    // this validates the complete host discovery path through DiscImage,
    // track-relative LBA translation, ISO traversal and PS-X EXE loading.
    auto nested_executable = make_executable();
    nested_executable.resize(nemesis::psx_exe_header_size + 0x1000U);
    write_u32(nested_executable, 0x1CU, 0x1000U);
    write_u32(nested_executable, 0x28U, 0x80011000U);
    write_u32(nested_executable,
        nemesis::psx_exe_header_size + 0xFFCU, 0xFACEB00CU);
    SyntheticBootDisc nested_fixture{};
    if (!populate_synthetic_boot_disc(
            nested_fixture, nested_executable, true, true, 20U, true))
        return fail(__LINE__);
    const auto nested_bin_path = root / "nested.bin";
    const auto nested_cue_path = root / "nested.cue";
    {
        std::ofstream bin(nested_bin_path, std::ios::binary);
        if (!bin) return fail(__LINE__);
        for (const auto& sector : nested_fixture.sectors)
            bin.write(reinterpret_cast<const char*>(sector.data()),
                      static_cast<std::streamsize>(sector.size()));
        if (!bin) return fail(__LINE__);
    }
    {
        std::ofstream cue(nested_cue_path, std::ios::binary);
        if (!cue) return fail(__LINE__);
        cue << "FILE \"nested.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\n"
               "INDEX 01 00:00:00\n";
        if (!cue) return fail(__LINE__);
    }
    nemesis::mips::PsxBootMachine nested_machine{};
    std::array<std::uint8_t, 2048U> nested_directory_scratch{};
    std::array<std::uint8_t, 4096U> nested_config_scratch{};
    std::array<std::byte, 8192U> nested_executable_scratch{};
    if (nested_machine.load_disc_executable(
            1U, nested_directory_scratch, nested_config_scratch,
            nested_executable_scratch).error !=
            nemesis::mips::PsxDiscBootError::disc_not_loaded ||
        nested_machine.insert_disc(nested_cue_path) !=
            nemesis::mips::PsxBootMachineMediaError::none)
        return fail(__LINE__);
    const auto invalid_cue_path = root / "invalid.cue";
    {
        std::ofstream invalid_cue(invalid_cue_path, std::ios::binary);
        if (!invalid_cue) return fail(__LINE__);
        invalid_cue << "this is not a valid CUE sheet\\n";
    }
    if (nested_machine.insert_disc(invalid_cue_path) !=
            nemesis::mips::PsxBootMachineMediaError::cue_open_failed ||
        !nested_machine.disc_loaded())
        return fail(__LINE__);
    const auto nested_result = nested_machine.load_disc_executable(
        1U, nested_directory_scratch, nested_config_scratch,
        nested_executable_scratch);
    std::uint32_t nested_payload_tail = 0U;
    if (!nested_result ||
        nested_result.executable_size != nested_executable.size() ||
        nested_machine.cpu().pc() != 0x80010000U ||
        nested_machine.bus().read32(0x80010FFCU, nested_payload_tail) !=
            nemesis::mips::MemoryAccess::success ||
        nested_payload_tail != 0xFACEB00CU ||
        nested_machine.step() != nemesis::mips::StepResult::executed ||
        nested_machine.cpu().read_gpr(8U) != 42U)
        return fail(__LINE__);
    return true;
}

} // namespace

auto test_psx_exe_loader() -> bool {
    using nemesis::mips::CpuState;
    using nemesis::mips::GuestMemory;
    using nemesis::mips::PsxExeLoadError;
    using nemesis::mips::StepResult;
    using nemesis::mips::load_psx_exe;
    using nemesis::mips::step_instruction;

    auto file = make_executable();

    // Parser boundary cases must fail before exposing a partial executable
    // view or changing any CPU/memory state in the loader.
    const std::vector<std::byte> short_header(
        nemesis::psx_exe_header_size - 1U);
    const auto short_result = nemesis::parse_psx_exe(short_header);
    if (short_result.error != nemesis::PsxExeError::file_too_small)
        return false;

    auto short_payload = file;
    write_u32(short_payload, 0x1CU, 0x801U);
    const auto short_payload_result = nemesis::parse_psx_exe(short_payload);
    if (short_payload_result.error != nemesis::PsxExeError::payload_too_small)
        return false;

    auto wrapping_load = file;
    write_u32(wrapping_load, 0x18U, 0xFFFFFFFCU);
    const auto wrapping_result = nemesis::parse_psx_exe(wrapping_load);
    if (wrapping_result.error != nemesis::PsxExeError::load_range_overflow)
        return false;

    GuestMemory memory;
    CpuState state{};
    state.write_gpr(10U, 0xDEADBEEFU);
    state.write_cop0(12U, 0xFFFFFFFFU);

    if (memory.write32(0x80011000U, 0xFFFFFFFFU) !=
        nemesis::mips::MemoryAccess::success) return false;

    const auto loaded = load_psx_exe(file, state, memory);
    if (!loaded || state.pc() != 0x80010000U ||
        state.next_pc() != 0x80010004U ||
        state.read_gpr(28U) != 0x12345678U ||
        state.read_gpr(29U) != 0x801F1000U || state.read_gpr(30U) != 0x801F1000U ||
        state.read_gpr(10U) != 0U || state.read_cop0(12U) != 0U) return false;

    std::uint32_t word = 0U;
    if (memory.read32(0x80011000U, word) != nemesis::mips::MemoryAccess::success ||
        word != 0U) return false;

    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(8U) != 42U || state.pc() != 0x80010004U) return false;
    if (step_instruction(state, memory) != StepResult::executed ||
        state.read_gpr(9U) != 43U || state.pc() != 0x80010008U) return false;

    const auto old_pc = state.pc();
    const auto old_next_pc = state.next_pc();
    state.set_pc(0x80010009U);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.pc() != 0x80000080U ||
        state.read_cop0(14U) != 0x80010009U) return false;

    state.set_pc(0xBFC00000U);
    state.set_next_pc(0xBFC00004U);
    if (step_instruction(state, memory) != StepResult::exception_taken ||
        state.pc() != 0x80000080U ||
        state.read_cop0(14U) != 0xBFC00000U) return false;

    state.set_pc(old_pc);
    state.set_next_pc(old_next_pc);
    auto invalid_magic = file;
    invalid_magic[0] = std::byte{0};
    const auto invalid = load_psx_exe(invalid_magic, state, memory);
    if (invalid.error != PsxExeLoadError::invalid_executable ||
        invalid.parse_error != nemesis::PsxExeError::invalid_magic) return false;

    auto unmapped = file;
    write_u32(unmapped, 0x10U, 0xBFC00000U);
    write_u32(unmapped, 0x18U, 0xBFC00000U);
    const auto unmapped_result = load_psx_exe(unmapped, state, memory);
    if (unmapped_result.error != PsxExeLoadError::memory_unmapped) return false;

    // A valid payload range paired with an unmapped BSS range must fail
    // before either guest memory or CPU state is changed.
    auto unmapped_bss = file;
    write_u32(unmapped_bss, 0x28U, 0xBFC00000U);
    write_u32(unmapped_bss, 0x2CU, 4U);
    if (memory.write32(0x80010000U, 0xA55AA55AU) !=
            nemesis::mips::MemoryAccess::success)
        return false;
    state.set_pc(0x80001234U);
    state.set_next_pc(0x80001238U);
    state.write_gpr(8U, 0x13579BDFU);
    const auto rejected_bss = load_psx_exe(unmapped_bss, state, memory);
    std::uint32_t preserved_payload = 0U;
    if (rejected_bss.error != PsxExeLoadError::memory_unmapped ||
        memory.read32(0x80010000U, preserved_payload) !=
            nemesis::mips::MemoryAccess::success ||
        preserved_payload != 0xA55AA55AU ||
        state.pc() != 0x80001234U ||
        state.next_pc() != 0x80001238U ||
        state.read_gpr(8U) != 0x13579BDFU)
        return false;

    auto bad_stack = file;
    write_u32(bad_stack, 0x30U, 0xFFFFFFFCU);
    write_u32(bad_stack, 0x34U, 8U);
    const auto stack_result = load_psx_exe(bad_stack, state, memory);
    if (stack_result.error != PsxExeLoadError::stack_overflow) return false;

    // A non-overflowing stack pointer must still resolve to mapped guest
    // memory. Rejection is transactional for both CPU state and payload RAM.
    auto unmapped_stack = file;
    write_u32(unmapped_stack, 0x30U, 0xBFC01000U);
    write_u32(unmapped_stack, 0x34U, 0U);
    if (memory.write32(0x80010000U, 0xA55AA55AU) !=
            nemesis::mips::MemoryAccess::success)
        return false;
    state.set_pc(0x80001234U);
    state.set_next_pc(0x80001238U);
    state.write_gpr(8U, 0x13579BDFU);
    const auto rejected_stack = load_psx_exe(unmapped_stack, state, memory);
    std::uint32_t preserved_stack_payload = 0U;
    if (rejected_stack.error != PsxExeLoadError::memory_unmapped ||
        memory.read32(0x80010000U, preserved_stack_payload) !=
            nemesis::mips::MemoryAccess::success ||
        preserved_stack_payload != 0xA55AA55AU ||
        state.pc() != 0x80001234U ||
        state.next_pc() != 0x80001238U ||
        state.read_gpr(8U) != 0x13579BDFU)
        return false;

    // A stack pointer may be one-past the mapped RAM window: the final
    // word below SP is still writable through the KSEG0 RAM alias.
    auto boundary_stack = file;
    write_u32(boundary_stack, 0x30U, 0x80800000U);
    write_u32(boundary_stack, 0x34U, 0U);
    const auto boundary_stack_result = load_psx_exe(
        boundary_stack, state, memory);
    if (!boundary_stack_result || state.read_gpr(29U) != 0x80800000U ||
        state.read_gpr(30U) != 0x80800000U)
        return false;

    // A zero stack base means the caller's SP/FP are retained.
    auto no_stack = file;
    write_u32(no_stack, 0x30U, 0U);
    write_u32(no_stack, 0x34U, 0U);
    state.write_gpr(29U, 0x801EE000U);
    state.write_gpr(30U, 0x801ED000U);
    const auto no_stack_result = load_psx_exe(no_stack, state, memory);
    if (!no_stack_result || state.read_gpr(29U) != 0x801EE000U ||
        state.read_gpr(30U) != 0x801ED000U) return false;

    auto bad_entry = file;
    write_u32(bad_entry, 0x10U, 0x80010002U);
    const auto entry_result = load_psx_exe(bad_entry, state, memory);
    if (entry_result.error != PsxExeLoadError::invalid_entry_point) return false;

    // The final aligned word inside the payload is a valid entry point.
    auto last_payload_entry = file;
    write_u32(last_payload_entry, 0x10U, 0x800107FCU);
    const auto last_payload_result = load_psx_exe(
        last_payload_entry, state, memory);
    if (!last_payload_result || state.pc() != 0x800107FCU ||
        state.next_pc() != 0x80010800U)
        return false;

    // Aligned entry points before or after the loaded payload are invalid.
    // Rejection must happen before the loader publishes payload or CPU state.
    auto before_payload_entry = file;
    write_u32(before_payload_entry, 0x10U, 0x8000FFFCU);
    const auto before_payload_result = load_psx_exe(
        before_payload_entry, state, memory);
    if (before_payload_result.error != PsxExeLoadError::invalid_entry_point)
        return false;

    auto out_of_range_entry = file;
    write_u32(out_of_range_entry, 0x10U, 0x80020000U);
    if (memory.write32(0x80010000U, 0xA55AA55AU) !=
        nemesis::mips::MemoryAccess::success)
        return false;
    state.set_pc(0x80001234U);
    state.set_next_pc(0x80001238U);
    state.write_gpr(8U, 0x13579BDFU);
    const auto invalid_range_entry = load_psx_exe(
        out_of_range_entry, state, memory);
    std::uint32_t preserved_entry_payload = 0U;
    if (invalid_range_entry.error != PsxExeLoadError::invalid_entry_point ||
        memory.read32(0x80010000U, preserved_entry_payload) !=
            nemesis::mips::MemoryAccess::success ||
        preserved_entry_payload != 0xA55AA55AU ||
        state.pc() != 0x80001234U ||
        state.next_pc() != 0x80001238U ||
        state.read_gpr(8U) != 0x13579BDFU)
        return false;

    // Full-machine handoff: the same PS-X EXE fixture must load into the
    // RAM owned by PsxBus and execute through the timed CPU/bus path.
    nemesis::mips::PsxBus bus{};
    CpuState bus_state{};
    // Prove the bus-backed overload clears pre-existing BSS bytes rather
    // than merely observing freshly zero-initialized RAM.
    if (bus.write32(0x80011000U, 0xFFFFFFFFU) !=
        nemesis::mips::MemoryAccess::success)
        return false;
    const auto bus_loaded = load_psx_exe(file, bus_state, bus);
    if (!bus_loaded || bus_state.pc() != 0x80010000U ||
        bus_state.next_pc() != 0x80010004U ||
        bus_state.read_gpr(28U) != 0x12345678U ||
        bus_state.read_gpr(29U) != 0x801F1000U ||
        step_instruction(bus_state, bus) != StepResult::executed ||
        bus_state.read_gpr(8U) != 42U ||
        step_instruction(bus_state, bus) != StepResult::executed ||
        bus_state.read_gpr(9U) != 43U ||
        bus_state.cpu_shared_clock_scheduler().ledger().total_cycles == 0U)
        return false;
    std::uint32_t bus_bss = 0xFFFFFFFFU;
    if (bus.read32(0x80011000U, bus_bss) !=
            nemesis::mips::MemoryAccess::success || bus_bss != 0U)
        return false;

    // Disc-level boot discovery reads SYSTEM.CNF and the referenced PS-X EXE
    // through the CD-ROM sector-source contract, then hands off to the timed
    // PsxBus loader. This deliberately bypasses BIOS firmware execution.
    SyntheticBootDisc boot_disc{};
    const auto boot_fixture = make_executable();
    if (!populate_synthetic_boot_disc(boot_disc, boot_fixture)) return false;
    nemesis::mips::PsxBus boot_bus{};
    CpuState boot_state{};
    std::array<std::uint8_t, 2048U> boot_directory_scratch{};
    std::array<std::uint8_t, 128U> boot_config_scratch{};
    std::array<std::byte, 0x5000U> boot_executable_buffer{};
    const auto disc_boot = nemesis::mips::load_psx_exe_from_disc(
        boot_disc, 1U, boot_state, boot_bus, boot_directory_scratch,
        boot_config_scratch, boot_executable_buffer);
    if (!disc_boot || disc_boot.executable_size != boot_fixture.size() ||
        boot_state.pc() != 0x80010000U ||
        boot_state.read_gpr(28U) != 0x12345678U ||
        step_instruction(boot_state, boot_bus) != StepResult::executed ||
        boot_state.read_gpr(8U) != 42U)
        return false;

    // Exercise the complete host disc-to-EXE wrapper with a descriptor
    // sequence containing a boot record and supplementary descriptor
    // before the PVD, so discovery must continue until type 1 is found.
    auto reordered_pvd_disc = boot_disc;
    reordered_pvd_disc.sectors[18U] = reordered_pvd_disc.sectors[16U];
    auto& boot_record = reordered_pvd_disc.sectors[16U];
    boot_record.fill(0U);
    boot_record[0U] = 0U;
    constexpr std::array<std::uint8_t, 5U> volume_id{'C', 'D', '0', '0', '1'};
    std::copy(volume_id.begin(), volume_id.end(), boot_record.begin() + 1);
    boot_record[6U] = 1U;
    auto& supplementary_descriptor = reordered_pvd_disc.sectors[17U];
    supplementary_descriptor.fill(0U);
    supplementary_descriptor[0U] = 2U;
    std::copy(volume_id.begin(), volume_id.end(), supplementary_descriptor.begin() + 1);
    supplementary_descriptor[6U] = 1U;
    auto& volume_terminator = reordered_pvd_disc.sectors[19U];
    volume_terminator.fill(0U);
    volume_terminator[0U] = 255U;
    std::copy(volume_id.begin(), volume_id.end(), volume_terminator.begin() + 1);
    volume_terminator[6U] = 1U;
    nemesis::mips::PsxBus reordered_pvd_bus{};
    CpuState reordered_pvd_state{};
    const auto reordered_pvd_boot = nemesis::mips::load_psx_exe_from_disc(
        reordered_pvd_disc, 1U, reordered_pvd_state, reordered_pvd_bus,
        boot_directory_scratch, boot_config_scratch, boot_executable_buffer);
    if (!reordered_pvd_boot ||
        reordered_pvd_boot.executable_size != boot_fixture.size() ||
        reordered_pvd_state.pc() != 0x80010000U ||
        step_instruction(reordered_pvd_state, reordered_pvd_bus) !=
            StepResult::executed || reordered_pvd_state.read_gpr(8U) != 42U)
        return false;

    // Exercise both ends of the bounded descriptor scan: a PVD at
    // the final accepted LBA (271) must load, while a PVD immediately beyond
    // the 256-sector scan window (272) must not be discovered.
    SyntheticBootDisc last_descriptor_disc{};
    if (!populate_synthetic_boot_disc(
            last_descriptor_disc, boot_fixture, false, false, 300U))
        return false;
    const auto primary_descriptor = last_descriptor_disc.sectors[16U];
    for (std::uint32_t lba = 16U; lba < 271U; ++lba) {
        auto& descriptor = last_descriptor_disc.sectors[lba];
        descriptor.fill(0U);
        descriptor[0U] = 2U;
        constexpr std::array<std::uint8_t, 5U> id{'C', 'D', '0', '0', '1'};
        std::copy(id.begin(), id.end(), descriptor.begin() + 1);
        descriptor[6U] = 1U;
    }
    last_descriptor_disc.sectors[271U] = primary_descriptor;
    nemesis::mips::PsxBus last_descriptor_bus{};
    CpuState last_descriptor_state{};
    const auto last_descriptor_boot = nemesis::mips::load_psx_exe_from_disc(
        last_descriptor_disc, 1U, last_descriptor_state, last_descriptor_bus,
        boot_directory_scratch, boot_config_scratch, boot_executable_buffer);
    if (!last_descriptor_boot ||
        last_descriptor_boot.executable_size != boot_fixture.size() ||
        last_descriptor_state.pc() != 0x80010000U ||
        step_instruction(last_descriptor_state, last_descriptor_bus) !=
            StepResult::executed || last_descriptor_state.read_gpr(8U) != 42U)
        return false;

    SyntheticBootDisc beyond_descriptor_disc{};
    if (!populate_synthetic_boot_disc(
            beyond_descriptor_disc, boot_fixture, false, false, 300U))
        return false;
    for (std::uint32_t lba = 16U; lba < 272U; ++lba) {
        auto& descriptor = beyond_descriptor_disc.sectors[lba];
        descriptor.fill(0U);
        descriptor[0U] = 2U;
        constexpr std::array<std::uint8_t, 5U> id{'C', 'D', '0', '0', '1'};
        std::copy(id.begin(), id.end(), descriptor.begin() + 1);
        descriptor[6U] = 1U;
    }
    beyond_descriptor_disc.sectors[272U] = primary_descriptor;
    nemesis::mips::PsxBus beyond_descriptor_bus{};
    CpuState beyond_descriptor_state{};
    const auto beyond_descriptor_boot = nemesis::mips::load_psx_exe_from_disc(
        beyond_descriptor_disc, 1U, beyond_descriptor_state,
        beyond_descriptor_bus, boot_directory_scratch, boot_config_scratch,
        boot_executable_buffer);
    if (beyond_descriptor_boot ||
        beyond_descriptor_boot.iso_error !=
            nemesis::disc::Iso9660Error::primary_volume_descriptor_not_found ||
        beyond_descriptor_state.pc() != 0U)
        return false;

    // The selected ISO data track need not be track 1 or start at LBA 150.
    // Rebase the same image on track 2 and verify that the loader uses the
    // selected TOC entry rather than a hard-coded first-track offset.
    auto second_data_track_disc = boot_disc;
    second_data_track_disc.data_track_number = 2U;
    second_data_track_disc.data_track_start_lba = 300U;
    nemesis::mips::PsxBus second_data_track_bus{};
    CpuState second_data_track_state{};
    const auto second_data_track_result =
        nemesis::mips::load_psx_exe_from_disc(
            second_data_track_disc, 2U, second_data_track_state,
            second_data_track_bus, boot_directory_scratch,
            boot_config_scratch, boot_executable_buffer);
    if (!second_data_track_result ||
        second_data_track_result.executable_size != boot_fixture.size() ||
        second_data_track_state.pc() != 0x80010000U ||
        step_instruction(second_data_track_state, second_data_track_bus) !=
            StepResult::executed || second_data_track_state.read_gpr(8U) != 42U)
        return false;

    // Exercise the real host disc-to-RAM path with an EXE whose payload
    // spans nine sectors and ends with a partial word. The ISO file itself
    // therefore spans ten sectors including the 0x800-byte EXE header.
    auto long_payload_executable = make_executable();
    long_payload_executable.resize(
        nemesis::psx_exe_header_size + 0x4003U);
    write_u32(long_payload_executable, 0x1CU, 0x4003U);
    write_u32(long_payload_executable, 0x28U, 0x80012000U);
    write_u32(long_payload_executable, 0x2CU, 6U);
    for (std::size_t offset = 0x800U; offset < 0x4000U; ++offset)
        long_payload_executable[nemesis::psx_exe_header_size + offset] =
            static_cast<std::byte>((offset * 37U + 11U) & 0xFFU);
    long_payload_executable[nemesis::psx_exe_header_size + 0x4000U] =
        std::byte{0xA1U};
    long_payload_executable[nemesis::psx_exe_header_size + 0x4001U] =
        std::byte{0xB2U};
    long_payload_executable[nemesis::psx_exe_header_size + 0x4002U] =
        std::byte{0xC3U};
    SyntheticBootDisc long_payload_executable_disc{};
    if (!populate_synthetic_boot_disc(
            long_payload_executable_disc, long_payload_executable))
        return false;
    nemesis::mips::PsxBus long_payload_executable_bus{};
    CpuState long_payload_executable_state{};
    const auto long_payload_executable_result =
        nemesis::mips::load_psx_exe_from_disc(
            long_payload_executable_disc, 1U,
            long_payload_executable_state, long_payload_executable_bus,
            boot_directory_scratch, boot_config_scratch,
            boot_executable_buffer);
    if (!long_payload_executable_result ||
        long_payload_executable_result.executable_size !=
            long_payload_executable.size() ||
        long_payload_executable_state.pc() != 0x80010000U)
        return false;
    for (std::size_t offset : {0x4000U, 0x4001U, 0x4002U}) {
        std::uint8_t actual = 0U;
        const auto expected = std::to_integer<std::uint8_t>(
            long_payload_executable[
                nemesis::psx_exe_header_size + offset]);
        if (long_payload_executable_bus.memory().read8(
                0x80010000U + static_cast<std::uint32_t>(offset), actual) !=
                nemesis::mips::MemoryAccess::success ||
            actual != expected)
            return false;
    }
    std::uint32_t multi_sector_bss = 0xFFFFFFFFU;
    if (long_payload_executable_bus.read32(
            0x80012000U, multi_sector_bss) !=
            nemesis::mips::MemoryAccess::success ||
        multi_sector_bss != 0U)
        return false;

    // SYSTEM.CNF is deliberately placed after the executable directory
    // entry. Host-side boot discovery must search by identifier, not record
    // position, before resolving the BOOT path.
    SyntheticBootDisc reordered_boot_disc{};
    if (!populate_synthetic_boot_disc(
            reordered_boot_disc, boot_fixture, false, false, 20U, true))
        return false;
    nemesis::mips::PsxBus reordered_boot_bus{};
    CpuState reordered_boot_state{};
    const auto reordered_boot = nemesis::mips::load_psx_exe_from_disc(
        reordered_boot_disc, 1U, reordered_boot_state, reordered_boot_bus,
        boot_directory_scratch, boot_config_scratch, boot_executable_buffer);
    if (!reordered_boot ||
        reordered_boot.executable_size != boot_fixture.size() ||
        reordered_boot_state.pc() != 0x80010000U)
        return false;

    // The root directory may span multiple logical blocks. Place its
    // SYSTEM.CNF entry in the second block and ensure the complete disc boot
    // resolver reads the declared directory extent rather than one sector.
    SyntheticBootDisc multi_block_root_disc{};
    if (!populate_synthetic_boot_disc(
            multi_block_root_disc, boot_fixture, false, false, 20U, true, true))
        return false;
    nemesis::mips::PsxBus multi_block_root_bus{};
    CpuState multi_block_root_state{};
    std::array<std::uint8_t, 2048U> multi_block_root_directory{};
    const auto multi_block_root_result = nemesis::mips::load_psx_exe_from_disc(
        multi_block_root_disc, 1U, multi_block_root_state, multi_block_root_bus,
        multi_block_root_directory, boot_config_scratch, boot_executable_buffer);
    if (!multi_block_root_result ||
        multi_block_root_result.executable_size != boot_fixture.size() ||
        multi_block_root_state.pc() != 0x80010000U ||
        multi_block_root_state.read_gpr(28U) != 0x12345678U)
        return false;

    // The host-side ISO scanner must continue across a third logical
    // block as well, while retaining only a one-sector caller scratch buffer.
    // SYSTEM.CNF and the executable record are placed only in root block 3.
    SyntheticBootDisc three_block_root_disc{};
    if (!populate_synthetic_boot_disc(
            three_block_root_disc, boot_fixture, false, false, 20U, true,
            true, false, true))
        return false;
    nemesis::mips::PsxBus three_block_root_bus{};
    CpuState three_block_root_state{};
    const auto three_block_root_result = nemesis::mips::load_psx_exe_from_disc(
        three_block_root_disc, 1U, three_block_root_state, three_block_root_bus,
        multi_block_root_directory, boot_config_scratch, boot_executable_buffer);
    if (!three_block_root_result ||
        three_block_root_result.executable_size != boot_fixture.size() ||
        three_block_root_state.pc() != 0x80010000U ||
        three_block_root_state.read_gpr(28U) != 0x12345678U ||
        step_instruction(three_block_root_state, three_block_root_bus) !=
            StepResult::executed ||
        three_block_root_state.read_gpr(8U) != 42U)
        return false;

    // ISO directory extents need not end on a 2048-byte boundary. A
    // 5000-byte root extent occupies three sectors, but only 904 bytes of
    // the final sector belong to the directory and may be scanned.
    SyntheticBootDisc partial_final_root_disc{};
    if (!populate_synthetic_boot_disc(
            partial_final_root_disc, boot_fixture, false, false, 20U, true,
            true, false, true, 5000U))
        return false;
    nemesis::mips::PsxBus partial_final_root_bus{};
    CpuState partial_final_root_state{};
    const auto partial_final_root_result = nemesis::mips::load_psx_exe_from_disc(
        partial_final_root_disc, 1U, partial_final_root_state,
        partial_final_root_bus, multi_block_root_directory,
        boot_config_scratch, boot_executable_buffer);
    if (!partial_final_root_result ||
        partial_final_root_result.executable_size != boot_fixture.size() ||
        partial_final_root_state.pc() != 0x80010000U ||
        partial_final_root_state.read_gpr(28U) != 0x12345678U ||
        step_instruction(partial_final_root_state, partial_final_root_bus) !=
            StepResult::executed ||
        partial_final_root_state.read_gpr(8U) != 42U)
        return false;

    // Missing tracks and undersized caller buffers fail before changing CPU
    // state or attempting a partial executable load.
    const auto committed_pc = boot_state.pc();
    const auto missing_track = nemesis::mips::load_psx_exe_from_disc(
        boot_disc, 2U, boot_state, boot_bus, boot_directory_scratch,
        boot_config_scratch, boot_executable_buffer);
    if (missing_track.error != nemesis::mips::PsxDiscBootError::track_not_found ||
        boot_state.pc() != committed_pc)
        return false;
    std::array<std::byte, 16U> undersized_executable_buffer{};
    const auto undersized = nemesis::mips::load_psx_exe_from_disc(
        boot_disc, 1U, boot_state, boot_bus, boot_directory_scratch,
        boot_config_scratch, undersized_executable_buffer);
    if (undersized.error !=
            nemesis::mips::PsxDiscBootError::iso_discovery_failed ||
        undersized.iso_error !=
            nemesis::disc::Iso9660Error::output_buffer_too_small ||
        boot_state.pc() != committed_pc)
        return false;

    // A readable ISO may still contain an invalid PS-X EXE. The disc loader
    // must report that distinction without resetting CPU state or touching
    // the executable's destination RAM.
    auto malformed_executable = make_executable();
    malformed_executable[0U] = std::byte{0U};
    SyntheticBootDisc malformed_executable_disc{};
    if (!populate_synthetic_boot_disc(
            malformed_executable_disc, malformed_executable))
        return false;
    nemesis::mips::PsxBus malformed_executable_bus{};
    CpuState malformed_executable_state{};
    malformed_executable_state.set_pc(0x80001234U);
    malformed_executable_state.write_gpr(8U, 0xA5A55A5AU);
    const auto malformed_pc = malformed_executable_state.pc();
    const auto malformed_next_pc = malformed_executable_state.next_pc();
    constexpr std::uint32_t untouched_ram_marker = 0xC001D00DU;
    if (malformed_executable_bus.write32(
            0x80010000U, untouched_ram_marker) !=
        nemesis::mips::MemoryAccess::success)
        return false;
    const auto malformed_result = nemesis::mips::load_psx_exe_from_disc(
        malformed_executable_disc, 1U, malformed_executable_state,
        malformed_executable_bus, boot_directory_scratch,
        boot_config_scratch, boot_executable_buffer);
    std::uint32_t preserved_ram_marker = 0U;
    if (malformed_result.error !=
            nemesis::mips::PsxDiscBootError::executable_load_failed ||
        malformed_result.executable_result.error !=
            nemesis::mips::PsxExeLoadError::invalid_executable ||
        malformed_executable_state.pc() != malformed_pc ||
        malformed_executable_state.next_pc() != malformed_next_pc ||
        malformed_executable_state.read_gpr(8U) != 0xA5A55A5AU ||
        malformed_executable_bus.read32(
            0x80010000U, preserved_ram_marker) !=
            nemesis::mips::MemoryAccess::success ||
        preserved_ram_marker != untouched_ram_marker)
        return false;

    // Keep the synthetic guest BIOS fixture within one payload sector: its
    // hand-written guest program intentionally models only that sector.
    // Exercise a multi-sector SYSTEM.CNF whose BOOT assignment begins in the
    // second sector through the host discovery path before loading the EXE.
    auto multi_sector_executable = make_executable();
    multi_sector_executable.resize(
        nemesis::psx_exe_header_size + 0x1000U);
    write_u32(multi_sector_executable, 0x1CU, 0x1000U);
    write_u32(multi_sector_executable, 0x28U, 0x80011000U);
    write_u32(multi_sector_executable,
        nemesis::psx_exe_header_size + 0xFFCU, 0xC0DEC0DEU);
    SyntheticBootDisc multi_sector_disc{};
    if (!populate_synthetic_boot_disc(
            multi_sector_disc, multi_sector_executable, true, true, 20U, true))
        return false;
    nemesis::mips::PsxBus multi_sector_bus{};
    CpuState multi_sector_state{};
    std::array<std::uint8_t, 2048U> multi_sector_directory{};
    std::array<std::uint8_t, 4096U> multi_sector_config{};
    std::array<std::byte, 8192U> multi_sector_buffer{};
    const auto multi_sector_result = nemesis::mips::load_psx_exe_from_disc(
        multi_sector_disc, 1U, multi_sector_state, multi_sector_bus,
        multi_sector_directory, multi_sector_config, multi_sector_buffer);
    std::uint32_t final_payload_word = 0U;
    if (!multi_sector_result) {
        std::printf("nested ISO boot discovery failed: boot=%u iso=%u\\n",
            static_cast<unsigned>(multi_sector_result.error),
            static_cast<unsigned>(multi_sector_result.iso_error));
        return false;
    }
    if (multi_sector_result.executable_size != multi_sector_executable.size() ||
        multi_sector_state.pc() != 0x80010000U ||
        multi_sector_bus.read32(0x80010FFCU, final_payload_word) !=
            nemesis::mips::MemoryAccess::success ||
        final_payload_word != 0xC0DEC0DEU)
        return false;

    // Fail the final sector of a multi-sector executable after its earlier
    // sectors have been read. The staged ISO read must keep the caller's
    // executable buffer untouched, and the disc loader must not publish a
    // partial CPU or guest-RAM handoff.
    auto interrupted_disc = multi_sector_disc;
    interrupted_disc.failing_absolute_lba = 150U + 27U;
    nemesis::mips::PsxBus interrupted_bus{};
    CpuState interrupted_state{};
    interrupted_state.set_pc(0x80001234U);
    interrupted_state.write_gpr(8U, 0xA5A55A5AU);
    constexpr std::uint32_t interrupted_ram_marker = 0xB16B00B5U;
    if (interrupted_bus.write32(
            0x80010000U, interrupted_ram_marker) !=
        nemesis::mips::MemoryAccess::success)
        return false;
    std::array<std::byte, 8192U> interrupted_buffer{};
    interrupted_buffer.fill(std::byte{0x5AU});
    const auto interrupted_result = nemesis::mips::load_psx_exe_from_disc(
        interrupted_disc, 1U, interrupted_state, interrupted_bus,
        multi_sector_directory, multi_sector_config, interrupted_buffer);
    std::uint32_t interrupted_ram_after = 0U;
    if (interrupted_result.error !=
            nemesis::mips::PsxDiscBootError::iso_discovery_failed ||
        interrupted_result.iso_error !=
            nemesis::disc::Iso9660Error::sector_read_failed ||
        interrupted_state.pc() != 0x80001234U ||
        interrupted_state.read_gpr(8U) != 0xA5A55A5AU ||
        interrupted_bus.read32(0x80010000U, interrupted_ram_after) !=
            nemesis::mips::MemoryAccess::success ||
        interrupted_ram_after != interrupted_ram_marker ||
        !std::all_of(interrupted_buffer.begin(), interrupted_buffer.end(),
            [](std::byte value) { return value == std::byte{0x5AU}; }))
        return false;

    // The no-track overload uses TOC metadata and probes for the first
    // readable data track instead of requiring a hard-coded track number.
    SyntheticBootDisc auto_track_disc{};
    if (!populate_synthetic_boot_disc(
            auto_track_disc, multi_sector_executable, true, true, 20U, true))
        return false;
    auto_track_disc.data_track_number = 2U;
    auto_track_disc.data_track_start_lba = 300U;
    nemesis::mips::PsxBus auto_track_bus{};
    CpuState auto_track_state{};
    std::array<std::uint8_t, 2048U> auto_directory{};
    std::array<std::uint8_t, 4096U> auto_config{};
    std::array<std::byte, 8192U> auto_executable{};
    const auto auto_track_result = nemesis::mips::load_psx_exe_from_disc(
        auto_track_disc, auto_track_state, auto_track_bus,
        auto_directory, auto_config, auto_executable);
    if (!auto_track_result ||
        auto_track_result.executable_size != multi_sector_executable.size() ||
        auto_track_state.pc() != 0x80010000U)
        return false;

    if (!check_cue_disc_boot_handoff()) return false;

    return true;
}
