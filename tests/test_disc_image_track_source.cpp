#include <nemesis/disc/disc_image_track_source.hpp>
#include <nemesis/disc/cdrom_sector_integrity.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <array>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <span>

namespace {
void store_le32(std::array<std::uint8_t, 2352U>& raw,
                std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0U; i < 4U; ++i)
        raw[offset + i] = static_cast<std::uint8_t>(value >> (i * 8U));
}

void finalize_raw_sector(std::array<std::uint8_t, 2352U>& raw,
                         bool mode2) {
    if (mode2 && (raw[18U] & 0x20U) != 0U) {
        store_le32(raw, 2348U,
            nemesis::disc::detail::edc(std::span<const std::uint8_t>(raw).subspan(16U, 2332U)));
        return;
    }
    if (mode2)
        store_le32(raw, 2072U,
            nemesis::disc::detail::edc(std::span<const std::uint8_t>(raw).subspan(16U, 2056U)));
    else
        store_le32(raw, 2064U,
            nemesis::disc::detail::edc(std::span<const std::uint8_t>(raw).first(2064U)));

    std::array<std::uint8_t, 2340U> source{};
    std::copy_n(raw.begin() + 12, source.size(), source.begin());
    if (mode2) std::fill_n(source.begin(), 4U, 0U);
    std::array<std::uint8_t, 172U> p{};
    nemesis::disc::detail::ecc_compute(source, 86U, 24U, 2U, 86U, p);
    std::copy(p.begin(), p.end(), raw.begin() + 2076);
    std::copy_n(raw.begin() + 12, source.size(), source.begin());
    if (mode2) std::fill_n(source.begin(), 4U, 0U);
    std::array<std::uint8_t, 104U> q{};
    nemesis::disc::detail::ecc_compute(source, 52U, 43U, 86U, 88U, q);
    std::copy(q.begin(), q.end(), raw.begin() + 2248);
}

void finalize_mode2_2336(std::array<std::uint8_t, 2352U>& raw) {
    if ((raw[2U] & 0x20U) != 0U) {
        const auto edc = nemesis::disc::detail::edc(
            std::span<const std::uint8_t>(raw).first(2332U));
        for (unsigned i = 0U; i < 4U; ++i)
            raw[2332U + i] = static_cast<std::uint8_t>(edc >> (i * 8U));
        return;
    }
    const auto edc = nemesis::disc::detail::edc(
        std::span<const std::uint8_t>(raw).first(2056U));
    for (unsigned i = 0U; i < 4U; ++i)
        raw[2056U + i] = static_cast<std::uint8_t>(edc >> (i * 8U));
    std::array<std::uint8_t, 2340U> source{};
    std::copy_n(raw.begin(), 2336U, source.begin() + 4);
    std::array<std::uint8_t, 172U> p{};
    nemesis::disc::detail::ecc_compute(source, 86U, 24U, 2U, 86U, p);
    std::copy(p.begin(), p.end(), raw.begin() + 2060);
    std::copy_n(raw.begin(), 2336U, source.begin() + 4);
    std::array<std::uint8_t, 104U> q{};
    nemesis::disc::detail::ecc_compute(source, 52U, 43U, 86U, 88U, q);
    std::copy(q.begin(), q.end(), raw.begin() + 2232);
}

auto make_raw_sector(std::uint16_t size, std::uint8_t mode,
                     std::uint8_t fill, bool form2 = false) -> std::array<std::uint8_t, 2352U> {
    std::array<std::uint8_t, 2352U> raw{};
    if (size == 2352U) {
        for (std::size_t i = 1U; i < 11U; ++i) raw[i] = 0xFFU;
        raw[12] = 0x00U;
        raw[13] = 0x02U;
        raw[14] = 0x00U;
        raw[15] = mode;
    }
    const std::size_t sub = mode == 2U ? (size == 2352U ? 16U : 0U) : 0U;
    if (mode == 2U) {
        raw[sub + 0U] = 1U;
        raw[sub + 1U] = 2U;
        raw[sub + 2U] = form2 ? 0x20U : 0U;
        raw[sub + 3U] = 4U;
        for (std::size_t i = 0U; i < 4U; ++i)
            raw[sub + 4U + i] = raw[sub + i];
    }
    const std::size_t data = mode == 2U ? sub + 8U : (size == 2352U ? 16U : 0U);
    const auto data_size = form2 ? 2324U : 2048U;
    for (std::size_t i = 0U; i < data_size; ++i)
        raw[data + i] = static_cast<std::uint8_t>(fill + (i & 0x3FU));
    if (size == 2352U) finalize_raw_sector(raw, mode == 2U);
    else if (size == 2336U && mode == 2U) finalize_mode2_2336(raw);
    return raw;
}

auto check_track(const std::filesystem::path& root, const std::string& name,
                 const std::string& mode_name, std::uint16_t sector_size,
                 std::uint8_t mode, bool form2, bool expected) -> bool {
    const auto bin_path = root / (name + ".bin");
    const auto cue_path = root / (name + ".cue");
    const auto raw = make_raw_sector(sector_size, mode, 0x40U, form2);
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) return false;
        bin.write(reinterpret_cast<const char*>(raw.data()), sector_size);
    }
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) return false;
        cue << "FILE \"" << name << ".bin\" BINARY\n"
               "TRACK 01 " << mode_name << "\n"
               "INDEX 01 00:00:00\n";
    }
    auto opened = nemesis::disc::DiscImage::open(cue_path);
    if (!opened) return false;
    nemesis::disc::DiscImageTrackSource source(opened.image, 1U);
    std::array<std::uint8_t, 2048U> decoded{};
    const bool result = source.read_user_data_sector(150U, decoded);
    if (result != expected) return false;
    if (expected) {
        for (std::size_t i = 0U; i < decoded.size(); ++i) {
            if (decoded[i] != static_cast<std::uint8_t>(0x40U + (i & 0x3FU)))
                return false;
        }
        std::array<std::uint8_t, 8U> header{};
        if (!source.read_sector_header(150U, header) ||
            header[0] != 0x00U || header[1] != 0x02U ||
            header[2] != 0x00U || header[3] != mode)
            return false;
        if (mode == 2U) {
            constexpr std::uint8_t subheader[] = {1U, 2U, 0U, 4U};
            for (std::size_t i = 0U; i < 4U; ++i)
                if (header[4U + i] != subheader[i]) return false;
        } else {
            for (std::size_t i = 0U; i < 4U; ++i)
                if (header[4U + i] != static_cast<std::uint8_t>(0x40U + i))
                    return false;
        }
    }
    return true;
}

auto fnv1a(std::span<const std::uint8_t> bytes) noexcept -> std::uint32_t {
    std::uint32_t hash = 0x811C9DC5U;
    for (const auto byte : bytes) {
        hash ^= byte;
        hash *= 0x01000193U;
    }
    return hash;
}

auto check_integrity_golden_vectors() -> bool {
    std::array<std::uint8_t, 2048U> edc_input{};
    for (std::size_t i = 0U; i < edc_input.size(); ++i)
        edc_input[i] = static_cast<std::uint8_t>(i & 0xFFU);
    if (nemesis::disc::detail::edc(edc_input) != 0xCD5184E2U)
        return false;

    // Fixed parity fingerprints generated with an independent bitwise
    // GF(2^8) reference implementation (polynomial 0x11D).
    std::array<std::uint8_t, 2340U> source{};
    for (std::size_t i = 0U; i < source.size(); ++i)
        source[i] = static_cast<std::uint8_t>((i * 37U + 11U) & 0xFFU);
    std::array<std::uint8_t, 172U> p{};
    if (!nemesis::disc::detail::ecc_compute(source, 86U, 24U, 2U, 86U, p) ||
        fnv1a(p) != 0xDC0B7675U)
        return false;
    std::copy(p.begin(), p.end(), source.begin() + 2064);
    std::array<std::uint8_t, 104U> q{};
    return nemesis::disc::detail::ecc_compute(
               source, 52U, 43U, 86U, 88U, q) &&
        fnv1a(q) == 0xAF818B8DU;
}

auto check_damaged_sector_rejected(
    const std::filesystem::path& root, const std::string& name,
    bool mode2, bool damage_ecc) -> bool {
    const auto bin_path = root / (name + ".bin");
    const auto cue_path = root / (name + ".cue");
    auto raw = make_raw_sector(2352U, mode2 ? 2U : 1U, 0x52U);
    raw[damage_ecc ? 2080U : 100U] ^= 0x01U;
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) return false;
        bin.write(reinterpret_cast<const char*>(raw.data()), 2352U);
    }
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) return false;
        cue << "FILE \"" << name << ".bin\" BINARY\n"
               "TRACK 01 " << (mode2 ? "MODE2/2352" : "MODE1/2352") << "\n"
               "INDEX 01 00:00:00\n";
    }
    const auto opened = nemesis::disc::DiscImage::open(cue_path);
    if (!opened) return false;
    nemesis::disc::DiscImageTrackSource source(opened.image, 1U);
    std::array<std::uint8_t, 2048U> decoded{};
    return !source.read_user_data_sector(150U, decoded);
}

auto check_xa_track(const std::filesystem::path& root, const std::string& name,
                    const std::string& mode_name, std::uint16_t sector_size,
                    std::uint8_t fill) -> bool {
    const auto bin_path = root / (name + ".bin");
    const auto cue_path = root / (name + ".cue");
    const auto raw = make_raw_sector(sector_size, 2U, fill, true);
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) return false;
        bin.write(reinterpret_cast<const char*>(raw.data()), sector_size);
    }
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) return false;
        cue << "FILE \"" << name << ".bin\" BINARY\n"
               "TRACK 01 " << mode_name << "\n"
               "INDEX 01 00:00:00\n";
    }
    auto opened = nemesis::disc::DiscImage::open(cue_path);
    if (!opened) return false;
    nemesis::disc::DiscImageTrackSource source(opened.image, 1U);
    nemesis::mips::XaAdpcmSectorInfo info{};
    std::array<std::uint8_t, 2304U> payload{};
    if (!source.read_xa_adpcm_sector(150U, info, payload)) return false;
    if (info.file_number != 1U || info.channel_number != 2U ||
        info.submode != 0x20U || info.coding != 4U) return false;
    for (std::size_t i = 0U; i < payload.size(); ++i) {
        if (payload[i] != static_cast<std::uint8_t>(fill + (i & 0x3FU)))
            return false;
    }
    return payload.back() == static_cast<std::uint8_t>(fill + (2303U & 0x3FU));
}


auto check_cue_index00_and_virtual_pregap(
    const std::filesystem::path& root) -> bool {
    const auto bin_path = root / "cue_index00_pregap.bin";
    const auto cue_path = root / "cue_index00_pregap.cue";
    constexpr std::size_t sector_bytes = 2048U;
    constexpr std::size_t sector_count = 5U;
    std::array<std::uint8_t, sector_bytes * sector_count> payload{};
    for (std::size_t sector = 0U; sector < sector_count; ++sector) {
        for (std::size_t byte = 0U; byte < sector_bytes; ++byte) {
            payload[sector * sector_bytes + byte] =
                static_cast<std::uint8_t>(0x20U + sector * 0x10U + (byte & 0x0FU));
        }
    }
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) return false;
        bin.write(reinterpret_cast<const char*>(payload.data()),
                  static_cast<std::streamsize>(payload.size()));
    }
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) return false;
        cue << "FILE \"cue_index00_pregap.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\n"
               "INDEX 01 00:00:00\n"
               "TRACK 02 MODE1/2048\n"
               "PREGAP 00:00:02\n"
               "INDEX 00 00:00:02\n"
               "INDEX 01 00:00:04\n";
    }

    const auto opened = nemesis::disc::DiscImage::open(cue_path);
    if (!opened) return false;
    const auto* track2 = opened.image.track_info(2U);
    if (track2 == nullptr || track2->index00_lba != 154U ||
        track2->index01_lba != 156U || track2->end_lba != 157U ||
        track2->virtual_pregap_frames != 2U || !track2->has_stored_index00)
        return false;

    // The virtual PREGAP occupies LBA 152-153 but has no bytes in the BIN.
    // The stored INDEX 00 pregap begins at LBA 154 and maps to file sector 2.
    if (opened.image.track_at_lba(152U) != nullptr ||
        opened.image.track_at_lba(153U) != nullptr ||
        opened.image.track_at_lba(154U) == nullptr ||
        opened.image.track_at_lba(154U)->number != 2U ||
        opened.image.track_at_lba(156U) == nullptr ||
        opened.image.track_at_lba(156U)->number != 2U ||
        opened.image.track_at_lba(157U) != nullptr)
        return false;

    std::array<std::byte, sector_bytes> decoded{};
    if (opened.image.read_disc_sector(152U, decoded) !=
            nemesis::disc::DiscImageError::sector_out_of_range ||
        opened.image.read_disc_sector(154U, decoded) !=
            nemesis::disc::DiscImageError::none)
        return false;
    for (std::size_t i = 0U; i < decoded.size(); ++i) {
        if (std::to_integer<std::uint8_t>(decoded[i]) != payload[2U * sector_bytes + i])
            return false;
    }
    if (opened.image.read_disc_sector(156U, decoded) !=
        nemesis::disc::DiscImageError::none)
        return false;
    for (std::size_t i = 0U; i < decoded.size(); ++i) {
        if (std::to_integer<std::uint8_t>(decoded[i]) != payload[4U * sector_bytes + i])
            return false;
    }
    if (opened.image.read_disc_sector(157U, decoded) !=
        nemesis::disc::DiscImageError::sector_out_of_range)
        return false;

    // Exercise the TOC-backed CD-ROM sector adapter across the same stored
    // INDEX 00 range; virtual PREGAP has no backing sector to return.
    nemesis::disc::DiscImageTrackSource source(opened.image);
    std::array<std::uint8_t, sector_bytes> user_data{};
    if (source.read_user_data_sector(152U, user_data) ||
        !source.read_user_data_sector(154U, user_data))
        return false;
    for (std::size_t i = 0U; i < user_data.size(); ++i) {
        if (user_data[i] != payload[2U * sector_bytes + i]) return false;
    }
    if (!source.read_user_data_sector(156U, user_data)) return false;
    for (std::size_t i = 0U; i < user_data.size(); ++i) {
        if (user_data[i] != payload[4U * sector_bytes + i]) return false;
    }
    return true;
}

auto check_cdrom_read_from_cue(const std::filesystem::path& root) -> bool {
    const auto bin_path = root / "cdrom_integration.bin";
    const auto cue_path = root / "cdrom_integration.cue";
    std::array<std::uint8_t, 2048U> expected{};
    for (std::size_t i = 0U; i < expected.size(); ++i)
        expected[i] = static_cast<std::uint8_t>((i * 13U + 7U) & 0xFFU);
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) return false;
        bin.write(reinterpret_cast<const char*>(expected.data()),
                  static_cast<std::streamsize>(expected.size()));
    }
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) return false;
        cue << "FILE \"cdrom_integration.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\n"
               "INDEX 01 00:00:00\n";
    }

    auto opened = nemesis::disc::DiscImage::open(cue_path);
    if (!opened) return false;
    nemesis::disc::DiscImageTrackSource source(opened.image);
    nemesis::mips::PsxBus bus{};
    bus.set_cdrom_sector_source(&source);
    constexpr auto base = nemesis::mips::CdromController::base_address;
    const auto write_cd = [&bus](std::uint32_t offset, std::uint8_t value) {
        return bus.write8(base + offset, value) ==
            nemesis::mips::MemoryAccess::success;
    };
    std::uint8_t response = 0U;
    if (!write_cd(0U, 0U) || !write_cd(2U, 0x00U) ||
        !write_cd(2U, 0x02U) || !write_cd(2U, 0x00U) ||
        !write_cd(1U, nemesis::mips::CdromController::command_setloc) ||
        bus.read8(base + 1U, response) != nemesis::mips::MemoryAccess::success ||
        !write_cd(1U, nemesis::mips::CdromController::command_read_s) ||
        bus.read8(base + 1U, response) != nemesis::mips::MemoryAccess::success)
        return false;

    bus.advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles);
    if (!write_cd(0U, 0U) || !write_cd(3U, 0x80U)) return false;
    for (const auto expected_byte : expected) {
        std::uint8_t actual = 0U;
        if (bus.read8(base + 2U, actual) != nemesis::mips::MemoryAccess::success ||
            actual != expected_byte)
            return false;
    }
    return true;
}

 
auto check_cdrom_dma3_from_cue(const std::filesystem::path& root) -> bool {
    const auto bin_path = root / "cdrom_dma3_integration.bin";
    const auto cue_path = root / "cdrom_dma3_integration.cue";
    std::array<std::uint8_t, 2048U> expected{};
    for (std::size_t i = 0U; i < expected.size(); ++i)
        expected[i] = static_cast<std::uint8_t>((i * 13U + 7U) & 0xFFU);
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) return false;
        bin.write(reinterpret_cast<const char*>(expected.data()),
                  static_cast<std::streamsize>(expected.size()));
    }
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) return false;
        cue << "FILE \"cdrom_dma3_integration.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\n"
               "INDEX 01 00:00:00\n";
    }

    auto opened = nemesis::disc::DiscImage::open(cue_path);
    if (!opened) return false;
    nemesis::disc::DiscImageTrackSource source(opened.image);
    nemesis::mips::PsxBus bus{};
    bus.set_cdrom_sector_source(&source);
    constexpr auto cd = nemesis::mips::CdromController::base_address;
    constexpr std::uint32_t dma_madr = 0x1F8010B0U;
    constexpr std::uint32_t dma_bcr = 0x1F8010B4U;
    constexpr std::uint32_t dma_chcr = 0x1F8010B8U;
    constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
    constexpr std::uint32_t dma_dicr = 0x1F8010F4U;
    constexpr std::uint32_t destination = 0x00004000U;
    const auto write_cd = [&bus](std::uint32_t offset, std::uint8_t value) {
        return bus.write8(cd + offset, value) ==
            nemesis::mips::MemoryAccess::success;
    };
    std::uint8_t response = 0U;
    if (!write_cd(0U, 0U) || !write_cd(2U, 0x00U) ||
        !write_cd(2U, 0x02U) || !write_cd(2U, 0x00U) ||
        !write_cd(1U, nemesis::mips::CdromController::command_setloc) ||
        bus.read8(cd + 1U, response) != nemesis::mips::MemoryAccess::success ||
        !write_cd(1U, nemesis::mips::CdromController::command_read_s) ||
        bus.read8(cd + 1U, response) != nemesis::mips::MemoryAccess::success)
        return false;

    bus.advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles);
    if (!write_cd(0U, 0U) || !write_cd(3U, 0x80U) ||
        bus.write32(dma_dpcr, 0x0765C321U) != nemesis::mips::MemoryAccess::success ||
        bus.write32(dma_dicr, (1U << 19U) | (1U << 23U)) !=
            nemesis::mips::MemoryAccess::success ||
        bus.write32(dma_madr, destination) != nemesis::mips::MemoryAccess::success ||
        bus.write32(dma_bcr, 512U) != nemesis::mips::MemoryAccess::success ||
        bus.write32(dma_chcr, 0x11000000U) != nemesis::mips::MemoryAccess::success)
        return false;

    bus.advance_cpu_cycles(
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    const auto expected_word = [&expected](std::size_t offset) {
        return static_cast<std::uint32_t>(expected[offset]) |
            (static_cast<std::uint32_t>(expected[offset + 1U]) << 8U) |
            (static_cast<std::uint32_t>(expected[offset + 2U]) << 16U) |
            (static_cast<std::uint32_t>(expected[offset + 3U]) << 24U);
    };
    for (std::size_t word_index = 0U; word_index < 512U; ++word_index) {
        std::uint32_t actual = 0U;
        if (bus.read32(destination + static_cast<std::uint32_t>(word_index * 4U),
                       actual) != nemesis::mips::MemoryAccess::success ||
            actual != expected_word(word_index * 4U))
            return false;
    }
    std::uint32_t control = 0U;
    std::uint32_t interrupt = 0U;
    if (bus.read32(dma_chcr, control) != nemesis::mips::MemoryAccess::success ||
        bus.read32(dma_dicr, interrupt) != nemesis::mips::MemoryAccess::success)
        return false;
    return (control & (1U << 24U)) == 0U &&
        (interrupt & ((1U << 27U) | (1U << 31U))) ==
            ((1U << 27U) | (1U << 31U)) &&
        (bus.interrupts().status() & (1U << 3U)) != 0U;
}



auto check_toc_sector_mode_switch(const std::filesystem::path& root) -> bool {
    const auto bin_path = root / "toc_mode_switch.bin";
    const auto cue_path = root / "toc_mode_switch.cue";
    const auto mode1 = make_raw_sector(2352U, 1U, 0x31U);
    const auto mode2 = make_raw_sector(2352U, 2U, 0x72U);
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) return false;
        bin.write(reinterpret_cast<const char*>(mode1.data()), 2352U);
        bin.write(reinterpret_cast<const char*>(mode2.data()), 2352U);
    }
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) return false;
        cue << "FILE \"toc_mode_switch.bin\" BINARY\n"
               "TRACK 01 MODE1/2352\n"
               "INDEX 01 00:00:00\n"
               "TRACK 02 MODE2/2352\n"
               "INDEX 01 00:00:01\n";
    }

    const auto opened = nemesis::disc::DiscImage::open(cue_path);
    if (!opened) return false;
    const auto* first = opened.image.track_info(1U);
    const auto* second = opened.image.track_info(2U);
    if (first == nullptr || second == nullptr ||
        first->index01_lba != 150U || second->index01_lba != 151U)
        return false;

    // BIOS-style TOC-backed source must select the track by absolute LBA,
    // then decode according to that track's sector mode.
    nemesis::disc::DiscImageTrackSource source(opened.image);
    std::array<std::uint8_t, 2048U> decoded{};
    if (!source.read_user_data_sector(150U, decoded)) return false;
    for (std::size_t i = 0U; i < decoded.size(); ++i)
        if (decoded[i] != static_cast<std::uint8_t>(0x31U + (i & 0x3FU)))
            return false;
    if (!source.read_user_data_sector(151U, decoded)) return false;
    for (std::size_t i = 0U; i < decoded.size(); ++i)
        if (decoded[i] != static_cast<std::uint8_t>(0x72U + (i & 0x3FU)))
            return false;

    std::array<std::uint8_t, 8U> header{};
    return source.read_sector_header(151U, header) &&
        header[3] == 2U && header[4] == 1U &&
        header[5] == 2U && header[6] == 0U && header[7] == 4U;
}

auto check_cdrom_toc_from_cue(const std::filesystem::path& root) -> bool {
    const auto bin_path = root / "cdrom_toc_integration.bin";
    const auto cue_path = root / "cdrom_toc_integration.cue";
    std::array<std::uint8_t, 4U * 2048U> sectors{};
    for (std::size_t i = 0U; i < sectors.size(); ++i)
        sectors[i] = static_cast<std::uint8_t>((i * 7U + 3U) & 0xFFU);
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) return false;
        bin.write(reinterpret_cast<const char*>(sectors.data()),
                  static_cast<std::streamsize>(sectors.size()));
    }
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) return false;
        cue << "FILE \"cdrom_toc_integration.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\n"
               "INDEX 01 00:00:00\n"
               "TRACK 02 MODE1/2048\n"
               "INDEX 01 00:00:02\n";
    }

    auto opened = nemesis::disc::DiscImage::open(cue_path);
    if (!opened) return false;
    nemesis::disc::DiscImageTrackSource source(opened.image);
    nemesis::mips::PsxBus bus{};
    bus.set_cdrom_sector_source(&source);
    constexpr auto base = nemesis::mips::CdromController::base_address;
    const auto write_cd = [&bus](std::uint32_t offset, std::uint8_t value) {
        return bus.write8(base + offset, value) ==
            nemesis::mips::MemoryAccess::success;
    };
    const auto read_response = [&bus](std::array<std::uint8_t, 3U>& response) {
        for (auto& value : response) {
            if (bus.read8(base + 1U, value) !=
                nemesis::mips::MemoryAccess::success)
                return false;
        }
        return true;
    };

    // GetTN must report the first and last CUE track through the live CD-ROM
    // response FIFO, not merely through DiscImage's host-side metadata API.
    std::array<std::uint8_t, 3U> response{};
    if (!write_cd(0U, 0U) ||
        !write_cd(1U, nemesis::mips::CdromController::command_gettn) ||
        !read_response(response) ||
        response[1] != 0x01U || response[2] != 0x02U)
        return false;

    // Track 02 starts at absolute LBA 152 (00:02:02 in CD-ROM MSF terms).
    // GetTD returns BCD minutes and seconds for that TOC entry.
    if (!write_cd(0U, 0U) || !write_cd(2U, 0x02U) ||
        !write_cd(1U, nemesis::mips::CdromController::command_gettd) ||
        !read_response(response) ||
        response[1] != 0x00U || response[2] != 0x02U)
        return false;

    // Track number zero requests the lead-out address; the four-sector image
    // ends at absolute LBA 154, whose minute/second fields are 00:02.
    if (!write_cd(0U, 0U) || !write_cd(2U, 0x00U) ||
        !write_cd(1U, nemesis::mips::CdromController::command_gettd) ||
        !read_response(response) ||
        response[1] != 0x00U || response[2] != 0x02U)
        return false;

    // Read the first sector of track 02 using the MSF reported by its TOC
    // entry. This cross-checks the TOC against the actual track/LBA mapper.
    if (!write_cd(0U, 0U) ||
        !write_cd(2U, 0x00U) || !write_cd(2U, 0x02U) ||
        !write_cd(2U, 0x02U) ||
        !write_cd(1U, nemesis::mips::CdromController::command_setloc) ||
        bus.read8(base + 1U, response[0]) !=
            nemesis::mips::MemoryAccess::success ||
        !write_cd(1U, nemesis::mips::CdromController::command_read_s) ||
        bus.read8(base + 1U, response[0]) !=
            nemesis::mips::MemoryAccess::success)
        return false;
    bus.advance_cpu_cycles(
        nemesis::mips::CdromController::normal_sector_period_cycles);
    if (!write_cd(0U, 0U) || !write_cd(3U, 0x80U)) return false;
    for (std::size_t i = 0U; i < 2048U; ++i) {
        std::uint8_t actual = 0U;
        const auto expected = sectors[2U * 2048U + i];
        if (bus.read8(base + 2U, actual) !=
                nemesis::mips::MemoryAccess::success ||
            actual != expected)
            return false;
    }

    return true;
}

} // namespace

auto test_disc_image_track_source() -> bool {
    if (!check_integrity_golden_vectors()) return false;
    const auto unique = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = std::filesystem::temp_directory_path() /
        ("nemesis-track-source-" + unique);
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    if (ec) return false;
    if (!check_toc_sector_mode_switch(root)) {
        std::filesystem::remove_all(root, ec);
        return false;
    }
    auto valid_mode1 = make_raw_sector(2352U, 1U, 0x31U);
    auto valid_mode2 = make_raw_sector(2352U, 2U, 0x42U);
    auto valid_mode2_2336 = make_raw_sector(2336U, 2U, 0x53U);
    auto valid_mode2_form2 = make_raw_sector(2352U, 2U, 0x64U, true);
    auto valid_mode2_2336_form2 = make_raw_sector(2336U, 2U, 0x75U, true);
    if (nemesis::disc::validate_cdrom_sector(
            valid_mode1, nemesis::disc::CdromSectorKind::mode1) !=
            nemesis::disc::CdromSectorIntegrity::valid ||
        nemesis::disc::validate_cdrom_sector(
            valid_mode2, nemesis::disc::CdromSectorKind::mode2_form1) !=
            nemesis::disc::CdromSectorIntegrity::valid ||
        nemesis::disc::validate_cdrom_mode2_2336(
            std::span<const std::uint8_t>(valid_mode2_2336).first(2336U)) !=
            nemesis::disc::CdromSectorIntegrity::valid ||
        nemesis::disc::validate_cdrom_sector(
            valid_mode2_form2, nemesis::disc::CdromSectorKind::mode2_form2) !=
            nemesis::disc::CdromSectorIntegrity::valid ||
        nemesis::disc::validate_cdrom_mode2_2336(
            std::span<const std::uint8_t>(valid_mode2_2336_form2).first(2336U)) !=
            nemesis::disc::CdromSectorIntegrity::valid) {
        std::filesystem::remove_all(root, ec);
        return false;
    }
    auto damaged_data = valid_mode1;
    damaged_data[100U] ^= 0x01U;
    auto damaged_parity = valid_mode2;
    damaged_parity[2080U] ^= 0x01U;
    auto damaged_form2_edc = valid_mode2_form2;
    damaged_form2_edc[2348U] ^= 0x01U;
    auto damaged_2336_form2_subheader = valid_mode2_2336_form2;
    damaged_2336_form2_subheader[4U] ^= 0x01U;
    if (nemesis::disc::validate_cdrom_sector(
            damaged_form2_edc, nemesis::disc::CdromSectorKind::mode2_form2) !=
            nemesis::disc::CdromSectorIntegrity::edc_mismatch ||
        nemesis::disc::validate_cdrom_mode2_2336(
            std::span<const std::uint8_t>(damaged_2336_form2_subheader).first(2336U)) !=
            nemesis::disc::CdromSectorIntegrity::invalid_subheader ||
        nemesis::disc::validate_cdrom_sector(
            damaged_data, nemesis::disc::CdromSectorKind::mode1) !=
            nemesis::disc::CdromSectorIntegrity::edc_mismatch ||
        nemesis::disc::validate_cdrom_sector(
            damaged_parity, nemesis::disc::CdromSectorKind::mode2_form1) !=
            nemesis::disc::CdromSectorIntegrity::ecc_mismatch) {
        std::filesystem::remove_all(root, ec);
        return false;
    }

    const bool ok =
        check_track(root, "mode1_2048", "MODE1/2048", 2048U, 1U, false, true) &&
        check_track(root, "mode1_2352", "MODE1/2352", 2352U, 1U, false, true) &&
        check_track(root, "mode2_2336", "MODE2/2336", 2336U, 2U, false, true) &&
        check_track(root, "mode2_2352", "MODE2/2352", 2352U, 2U, false, true) &&
        check_track(root, "mode2_form2", "MODE2/2352", 2352U, 2U, true, false) &&
        check_damaged_sector_rejected(root, "mode1_bad_edc", false, false) &&
        check_damaged_sector_rejected(root, "mode2_bad_ecc", true, true) &&
        check_xa_track(root, "xa_form2_2352", "MODE2/2352", 2352U, 0x64U) &&
        check_xa_track(root, "xa_form2_2336", "MODE2/2336", 2336U, 0x75U) &&
        check_cue_index00_and_virtual_pregap(root) &&
        check_cdrom_read_from_cue(root) &&
        check_cdrom_dma3_from_cue(root) &&
        check_cdrom_toc_from_cue(root);
    std::filesystem::remove_all(root, ec);
    return ok;
}
