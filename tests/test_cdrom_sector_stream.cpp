#include <nemesis/disc/disc_image_track_source.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

auto test_cdrom_sector_stream() -> bool {
    using nemesis::disc::DiscImage;
    using nemesis::disc::DiscImageTrackSource;
    using nemesis::mips::CdromController;
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::PsxBus;

    const auto unique = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto root = std::filesystem::temp_directory_path() /
        ("nemesis-cdrom-stream-" + unique);
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    if (ec) return false;
    const auto cleanup = [&root]() {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    };
    const auto fail = [&cleanup]() {
        cleanup();
        return false;
    };

    const auto bin_path = root / "sector.bin";
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) return fail();
        for (unsigned sector = 0U; sector < 2U; ++sector) {
            for (unsigned byte = 0U; byte < 2048U; ++byte) {
                bin.put(static_cast<char>((sector * 29U + byte) & 0xFFU));
            }
        }
    }
    const auto cue_path = root / "sector.cue";
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) return fail();
        cue << "FILE \"sector.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\n"
               "INDEX 01 00:00:00\n";
    }

    auto opened = DiscImage::open(cue_path);
    if (!opened) return fail();
    DiscImageTrackSource source(opened.image, 1U);
    // Channel 3 transfers one complete 2048-byte CD-ROM buffer into RAM.
    PsxBus dma_bus{};
    dma_bus.set_cdrom_sector_source(&source);
    constexpr std::uint32_t dma_cdrom_base = CdromController::base_address;
    constexpr std::uint32_t dma_madr = 0x1F8010B0U;
    constexpr std::uint32_t dma_bcr = 0x1F8010B4U;
    constexpr std::uint32_t dma_chcr = 0x1F8010B8U;
    constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
    constexpr std::uint32_t dma_dicr = 0x1F8010F4U;
    constexpr std::uint32_t dma_destination = 0x00004000U;
    if (dma_bus.write8(dma_cdrom_base, 1U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base + 2U, 0x01U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base, 0U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base + 2U, 0x00U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base + 2U, 0x02U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base + 2U, 0x00U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base + 1U, CdromController::command_setloc) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base, 1U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base + 3U, 0x04U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base, 0U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base, 1U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base + 3U, 0x1FU) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base, 0U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base + 1U, CdromController::command_read_n) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base, 0U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base, 1U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base + 3U, 0x04U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base, 0U) != MemoryAccess::success)
        return fail();
    dma_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (dma_bus.write32(dma_dpcr, 1U << 15U) != MemoryAccess::success ||
        dma_bus.write32(dma_dicr, (1U << 19U) | (1U << 23U)) != MemoryAccess::success ||
        dma_bus.write32(dma_madr, dma_destination) != MemoryAccess::success ||
        dma_bus.write32(dma_bcr, 0x00000200U) != MemoryAccess::success ||
        dma_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success)
        return fail();

    std::uint32_t dma_word = 0U;
    if (dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & ((1U << 24U) | (1U << 28U))) !=
            ((1U << 24U) | (1U << 28U)) ||
        dma_bus.read32(dma_dicr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 27U)) != 0U)
        return fail();
    // BFRD is asserted after DMA is armed; this CD-ROM register write
    // services the pending DMA request.
    if (dma_bus.write8(dma_cdrom_base + 3U, 0x80U) != MemoryAccess::success)
        return fail();
    dma_bus.advance_cpu_cycles(
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (unsigned i = 0U; i < 512U; ++i) {
        const auto expected = static_cast<std::uint32_t>((i * 4U) & 0xFFU) |
            (static_cast<std::uint32_t>((i * 4U + 1U) & 0xFFU) << 8U) |
            (static_cast<std::uint32_t>((i * 4U + 2U) & 0xFFU) << 16U) |
            (static_cast<std::uint32_t>((i * 4U + 3U) & 0xFFU) << 24U);
        if (dma_bus.read32(dma_destination + i * 4U, dma_word) !=
                MemoryAccess::success || dma_word != expected)
            return fail();
    }
    if (dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & ((1U << 24U) | (1U << 28U))) != 0U ||
        dma_bus.read32(dma_madr, dma_word) != MemoryAccess::success ||
        dma_word != dma_destination ||
        dma_bus.read32(dma_dicr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 27U)) == 0U || (dma_word & (1U << 31U)) == 0U)
        return fail();
    std::uint16_t dma_irq_status = 0U;
    if (dma_bus.read16(0x1F801070U, dma_irq_status) != MemoryAccess::success ||
        (dma_irq_status & (1U << 3U)) == 0U)
        return fail();

    // Re-arm manual DMA3 for the next ReadN sector. DMA3 does not chain
    // sectors automatically; the guest programs the next destination/BCR/CHCR.
    if (dma_bus.write8(dma_cdrom_base, 1U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base + 3U, 0x01U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base, 0U) != MemoryAccess::success)
        return fail();
    dma_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (dma_bus.write32(dma_madr, dma_destination + 2048U) != MemoryAccess::success ||
        dma_bus.write32(dma_bcr, 0x00000200U) != MemoryAccess::success ||
        dma_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success ||
        dma_bus.write8(dma_cdrom_base + 3U, 0x80U) != MemoryAccess::success)
        return fail();
    dma_bus.advance_cpu_cycles(
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (unsigned i = 0U; i < 512U; ++i) {
        const auto expected = static_cast<std::uint32_t>((29U + i * 4U) & 0xFFU) |
            (static_cast<std::uint32_t>((30U + i * 4U) & 0xFFU) << 8U) |
            (static_cast<std::uint32_t>((31U + i * 4U) & 0xFFU) << 16U) |
            (static_cast<std::uint32_t>((32U + i * 4U) & 0xFFU) << 24U);
        if (dma_bus.read32(dma_destination + 2048U + i * 4U, dma_word) !=
                MemoryAccess::success || dma_word != expected)
            return fail();
    }
    PsxBus bus{};
    bus.set_cdrom_sector_source(&source);
    constexpr std::uint32_t base = CdromController::base_address;
    std::uint8_t value = 0U;
    if (bus.write8(base, 1U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x01U) != MemoryAccess::success ||
        bus.write8(base, 0U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x00U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x02U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x00U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_setloc) != MemoryAccess::success ||
        bus.read8(base + 1U, value) != MemoryAccess::success || value != 0U ||
        bus.write8(base, 1U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x04U) != MemoryAccess::success ||
        bus.write8(base, 0U) != MemoryAccess::success)
        return fail();
    if (bus.write8(base, 1U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x1FU) != MemoryAccess::success ||
        bus.write8(base, 0U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_read_n) != MemoryAccess::success ||
        bus.write8(base, 1U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x04U) != MemoryAccess::success ||
        bus.write8(base, 0U) != MemoryAccess::success)
        return fail();
    bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if ((bus.interrupts().status() & (1U << 2U)) == 0U ||
        bus.write8(base, 1U) != MemoryAccess::success ||
        bus.read8(base + 3U, value) != MemoryAccess::success || value != 0x01U)
        return fail();
    if (bus.write8(base, 0U) != MemoryAccess::success ||
        bus.read8(base, value) != MemoryAccess::success || (value & 0x40U) != 0U ||
        bus.read8(base + 2U, value) != MemoryAccess::success || value != 0U ||
        bus.write8(base + 3U, 0x80U) != MemoryAccess::success ||
        bus.read8(base, value) != MemoryAccess::success || (value & 0x40U) == 0U)
        return fail();
    for (unsigned i = 0U; i < 2048U; ++i) {
        if (bus.read8(base + 2U, value) != MemoryAccess::success ||
            value != static_cast<std::uint8_t>(i & 0xFFU)) {
            return fail();
        }
    }
    if (bus.read8(base, value) != MemoryAccess::success || (value & 0x40U) != 0U)
        return fail();
    if (bus.read8(base + 2U, value) != MemoryAccess::success || value != 0U)
        return fail();

    // Drain + acknowledge the first sector, then verify the next LBA arrives.
    if (bus.write8(base, 1U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x01U) != MemoryAccess::success ||
        bus.write8(base, 0U) != MemoryAccess::success)
        return fail();
    bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if ((bus.interrupts().status() & (1U << 2U)) == 0U ||
        bus.write8(base + 3U, 0x80U) != MemoryAccess::success)
        return fail();
    for (unsigned i = 0U; i < 2048U; ++i) {
        if (bus.read8(base + 2U, value) != MemoryAccess::success ||
            value != static_cast<std::uint8_t>((29U + i) & 0xFFU))
            return fail();
    }

    // The two-sector synthetic image ends at LBA 151. A third ReadN
    // interval must report INT5 and terminate the stream.
    if (bus.write8(base, 1U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x01U) != MemoryAccess::success ||
        bus.write8(base, 0U) != MemoryAccess::success)
        return fail();
    bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (bus.write8(base, 1U) != MemoryAccess::success ||
        bus.read8(base + 3U, value) != MemoryAccess::success ||
        value != 0x10U)
        return fail();
    if (bus.write8(base + 3U, 0x10U) != MemoryAccess::success ||
        bus.write8(base, 0U) != MemoryAccess::success)
        return fail();
    bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (bus.write8(base, 1U) != MemoryAccess::success ||
        bus.read8(base + 3U, value) != MemoryAccess::success ||
        value != 0U)
        return fail();

    // ReadS is a one-sector transfer, unlike the continuous ReadN stream.
    // Double-speed mode halves the sector period; delivery must not happen
    // one cycle early and must stop after the first sector.
    PsxBus read_s_bus{};
    read_s_bus.set_cdrom_sector_source(&source);
    constexpr std::uint32_t read_s_base = CdromController::base_address;
    const auto write_cd = [&read_s_bus](std::uint32_t offset, std::uint8_t data) {
        return read_s_bus.write8(read_s_base + offset, data) == MemoryAccess::success;
    };
    if (!write_cd(0U, 1U) || !write_cd(2U, 0x01U) ||
        !write_cd(0U, 0U) || !write_cd(2U, 0x00U) ||
        !write_cd(2U, 0x02U) || !write_cd(2U, 0x00U) ||
        !write_cd(1U, CdromController::command_setloc) ||
        !write_cd(0U, 1U) || !write_cd(3U, 0x04U) ||
        !write_cd(0U, 0U) ||
        !write_cd(0U, 1U) || !write_cd(3U, 0x1FU) ||
        !write_cd(0U, 0U) ||
        !write_cd(2U, 0x80U) ||
        !write_cd(1U, CdromController::command_setmode) ||
        !write_cd(0U, 1U) || !write_cd(3U, 0x04U) ||
        !write_cd(0U, 0U) ||
        !write_cd(1U, CdromController::command_read_s))
        return fail();
    if (!write_cd(0U, 1U) ||
        read_s_bus.read8(read_s_base + 3U, value) != MemoryAccess::success ||
        value != 0x04U)
        return fail();
    read_s_bus.advance_cpu_cycles(
        CdromController::normal_sector_period_cycles / 2U - 1U);
    if (read_s_bus.read8(read_s_base + 3U, value) != MemoryAccess::success ||
        value != 0x04U || !write_cd(3U, 0x04U) || !write_cd(0U, 0U))
        return fail();
    read_s_bus.advance_cpu_cycles(1U);
    if (read_s_bus.read8(read_s_base + 3U, value) != MemoryAccess::success ||
        value != 0x01U || !write_cd(0U, 0U) || !write_cd(3U, 0x80U))
        return fail();
    for (unsigned i = 0U; i < 2048U; ++i) {
        if (read_s_bus.read8(read_s_base + 2U, value) != MemoryAccess::success ||
            value != static_cast<std::uint8_t>(i & 0xFFU))
            return fail();
    }
    if (!write_cd(0U, 1U) || !write_cd(3U, 0x01U) || !write_cd(0U, 0U))
        return fail();
    read_s_bus.advance_cpu_cycles(
        CdromController::normal_sector_period_cycles);
    if (!write_cd(0U, 1U) ||
        read_s_bus.read8(read_s_base + 3U, value) != MemoryAccess::success ||
        value != 0U)
        return fail();

    // Start one 1024-word DMA3 request before the first ReadN sector arrives.
    // The guest reasserts BFRD between sectors; DMA3 must retain its active
    // request and continue at the next RAM address without rewriting CHCR.
    PsxBus early_dma_bus{};
    early_dma_bus.set_cdrom_sector_source(&source);
    const auto early_cd_write = [&early_dma_bus](std::uint32_t offset,
                                                   std::uint8_t data) {
        return early_dma_bus.write8(dma_cdrom_base + offset, data) ==
            MemoryAccess::success;
    };
    constexpr std::uint32_t early_destination = 0x00006000U;
    if (!early_cd_write(0U, 0U) ||
        !early_cd_write(2U, 0x00U) ||
        !early_cd_write(2U, 0x02U) ||
        !early_cd_write(2U, 0x00U) ||
        !early_cd_write(1U, CdromController::command_setloc) ||
        early_dma_bus.read8(dma_cdrom_base + 1U, value) != MemoryAccess::success ||
        !early_cd_write(0U, 1U) || !early_cd_write(3U, 0x04U) ||
        !early_cd_write(0U, 0U) ||
        !early_cd_write(1U, CdromController::command_read_n) ||
        early_dma_bus.read8(dma_cdrom_base + 1U, value) != MemoryAccess::success ||
        !early_cd_write(0U, 1U) || !early_cd_write(3U, 0x04U) ||
        !early_cd_write(0U, 0U) ||
        early_dma_bus.write32(dma_dpcr, 1U << 15U) != MemoryAccess::success ||
        early_dma_bus.write32(dma_dicr, (1U << 19U) | (1U << 23U)) !=
            MemoryAccess::success ||
        early_dma_bus.write32(dma_madr, early_destination) != MemoryAccess::success ||
        early_dma_bus.write32(dma_bcr, 0x00000400U) != MemoryAccess::success ||
        early_dma_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success ||
        !early_cd_write(0U, 0U) || !early_cd_write(3U, 0x80U))
        return fail();
    early_dma_bus.advance_cpu_cycles(
        CdromController::normal_sector_period_cycles - 1U);
    if (early_dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) == 0U ||
        early_dma_bus.read32(early_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0U)
        return fail();
    early_dma_bus.advance_cpu_cycles(
        1U + 512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (unsigned i = 0U; i < 512U; ++i) {
        const auto expected = static_cast<std::uint32_t>((i * 4U) & 0xFFU) |
            (static_cast<std::uint32_t>((i * 4U + 1U) & 0xFFU) << 8U) |
            (static_cast<std::uint32_t>((i * 4U + 2U) & 0xFFU) << 16U) |
            (static_cast<std::uint32_t>((i * 4U + 3U) & 0xFFU) << 24U);
        if (early_dma_bus.read32(early_destination + i * 4U, dma_word) !=
                MemoryAccess::success || dma_word != expected)
            return fail();
    }
    if (early_dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) == 0U ||
        early_dma_bus.read32(dma_dicr, dma_word) != MemoryAccess::success ||
        (dma_word & ((1U << 27U) | (1U << 31U))) != 0U)
        return fail();

    // The first sector exhausted BFRD. Re-arm only the CD-ROM request, not
    // DMA3, then let the second sector arrive and finish the same transfer.
    if (!early_cd_write(0U, 0U) || !early_cd_write(3U, 0x80U))
        return fail();
    early_dma_bus.advance_cpu_cycles(
        CdromController::normal_sector_period_cycles +
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    for (unsigned i = 0U; i < 512U; ++i) {
        const auto expected = static_cast<std::uint32_t>((29U + i * 4U) & 0xFFU) |
            (static_cast<std::uint32_t>((30U + i * 4U) & 0xFFU) << 8U) |
            (static_cast<std::uint32_t>((31U + i * 4U) & 0xFFU) << 16U) |
            (static_cast<std::uint32_t>((32U + i * 4U) & 0xFFU) << 24U);
        if (early_dma_bus.read32(early_destination + 2048U + i * 4U, dma_word) !=
                MemoryAccess::success || dma_word != expected)
            return fail();
    }
    if (early_dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) != 0U ||
        early_dma_bus.read32(dma_dicr, dma_word) != MemoryAccess::success ||
        (dma_word & ((1U << 27U) | (1U << 31U))) !=
            ((1U << 27U) | (1U << 31U)))
        return fail();

    cleanup();
    return true;
}
