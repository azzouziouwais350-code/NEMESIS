#include <nemesis/mips/cdrom_controller.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <algorithm>
#include <cstdint>
#include <span>

class TestCdromSectorSource final : public nemesis::mips::CdromSectorSource {
public:
    auto read_user_data_sector(
        std::uint32_t lba, std::span<std::uint8_t> destination) noexcept -> bool override {
        if (lba < 150U || lba >= 160U || destination.size() != 2048U) return false;
        ++sectors_read;
        const auto marker = static_cast<std::uint8_t>(lba & 0xFFU);
        for (auto& byte : destination) byte = marker;
        return true;
    }
    auto read_sector_header(
        std::uint32_t lba, std::span<std::uint8_t> destination) noexcept -> bool override {
        if (lba != 150U || destination.size() != 8U) return false;
        constexpr std::uint8_t header[] = {
            0x00U, 0x02U, 0x00U, 0x01U, 0xA1U, 0xB2U, 0xC3U, 0xD4U
        };
        std::copy(header, header + 8U, destination.begin());
        return true;
    }
    auto get_track_range(std::uint8_t& first, std::uint8_t& last) const noexcept
        -> bool override {
        first = 1U;
        last = 2U;
        return true;
    }
    auto get_track_start_lba(std::uint8_t track, std::uint32_t& lba) const noexcept
        -> bool override {
        if (track == 1U) lba = 150U;
        else if (track == 2U) lba = 300U;
        else return false;
        return true;
    }
    auto get_lead_out_lba(std::uint32_t& lba) const noexcept -> bool override {
        lba = 450U;
        return true;
    }
    std::uint32_t sectors_read{};
};

auto test_cdrom_controller() -> bool {
    using nemesis::mips::CdromController;
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::PsxBus;

    PsxBus bus{};
    constexpr std::uint32_t base = CdromController::base_address;
    constexpr std::uint32_t irq = 1U << 2U;
    std::uint8_t value = 0U;

    if (bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x04U) != MemoryAccess::success ||
        bus.write8(base, 0x00U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_getstat) != MemoryAccess::success)
        return false;
    if ((bus.interrupts().status() & irq) == 0U ||
        bus.read8(base + 1U, value) != MemoryAccess::success || value != 0U)
        return false;
    if (bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x04U) != MemoryAccess::success ||
        (bus.interrupts().status() & irq) != 0U)
        return false;

    // SetMode consumes one parameter. Drain its response before GetParam.
    if (bus.write8(base, 0U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x20U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_setmode) != MemoryAccess::success ||
        bus.read8(base + 1U, value) != MemoryAccess::success || value != 0U)
        return false;
    if (bus.write8(base + 1U, CdromController::command_getparam) != MemoryAccess::success)
        return false;
    constexpr std::uint8_t expected[] = {0U, 0x20U, 0U, 0U};
    for (const auto expected_value : expected) {
        if (bus.read8(base + 1U, value) != MemoryAccess::success ||
            value != expected_value) return false;
    }
    if (bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x04U) != MemoryAccess::success)
        return false;

    // BCD MSF location is validated and retained without converting to absolute LBA.
    if (bus.write8(base, 0U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x12U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x34U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x56U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_setloc) != MemoryAccess::success ||
        bus.read8(base + 1U, value) != MemoryAccess::success || value != 0U)
        return false;
    if (bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x04U) != MemoryAccess::success ||
        bus.write8(base, 0x02U) != MemoryAccess::success ||
        bus.read8(base + 3U, value) != MemoryAccess::success || value != 0x04U ||
        bus.write8(base, 0x00U) != MemoryAccess::success)
        return false;

    // Invalid BCD generates INT5, sets the error bit and clears stale parameters.
    if (bus.write8(base, 0U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x1AU) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x00U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x00U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_setloc) != MemoryAccess::success ||
        bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.read8(base + 3U, value) != MemoryAccess::success || value != 0x10U)
        return false;
    if (bus.read8(base + 1U, value) != MemoryAccess::success || value != 0x01U ||
        bus.read8(base + 1U, value) != MemoryAccess::success || value != 0x20U)
        return false;

    // ReadN requires a configured sector source and a cycle tick before INT1.
    if (bus.write8(base, 0x00U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_read_n) != MemoryAccess::success ||
        bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.read8(base + 3U, value) != MemoryAccess::success || value != 0x10U)
        return false;

    // Decoder-clock regression: arrivals continue while INT1/BFRD service is delayed.
    // The two-entry unrequested queue keeps the newest sectors; a BFRD-promoted
    // sector remains immutable while later sectors arrive.
    PsxBus buffered_bus{};
    TestCdromSectorSource buffered_source{};
    buffered_bus.set_cdrom_sector_source(&buffered_source);
    const auto write_cd = [&buffered_bus](std::uint32_t offset, std::uint8_t data) {
        return buffered_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    constexpr auto sector_period = CdromController::normal_sector_period_cycles;
    if (!write_cd(0U, 0U) || !write_cd(2U, 0x00U) ||
        !write_cd(2U, 0x02U) || !write_cd(2U, 0x00U) ||
        !write_cd(1U, CdromController::command_setloc) ||
        buffered_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !write_cd(1U, CdromController::command_read_n))
        return false;
    buffered_bus.advance_cpu_cycles(sector_period * 3U);
    if (buffered_source.sectors_read != 3U ||
        !write_cd(0U, 1U) ||
        buffered_bus.read8(base + 3U, value) != MemoryAccess::success ||
        value != 0x01U || !write_cd(0U, 0U) || !write_cd(3U, 0x80U))
        return false;
    // The oldest of the two queued sectors (LBA 151) is now BFRD-locked.
    if (buffered_bus.read8(base + 2U, value) != MemoryAccess::success || value != 151U)
        return false;
    buffered_bus.advance_cpu_cycles(sector_period * 2U);
    if (buffered_source.sectors_read != 5U) return false;
    for (unsigned i = 1U; i < 2048U; ++i) {
        if (buffered_bus.read8(base + 2U, value) != MemoryAccess::success ||
            value != 151U) return false;
    }
    // The queue overflow discarded stale unrequested LBA 152; LBA 153 is next.
    if (!write_cd(3U, 0U) || !write_cd(3U, 0x80U) ||
        buffered_bus.read8(base + 2U, value) != MemoryAccess::success ||
        value != 153U)
        return false;

    // GetTN/GetTD read the optional TOC metadata from the configured source.
    PsxBus toc_bus{};
    TestCdromSectorSource toc_source{};
    toc_bus.set_cdrom_sector_source(&toc_source);
    if (toc_bus.write8(base, 0U) != MemoryAccess::success ||
        toc_bus.write8(base + 1U, CdromController::command_gettn) != MemoryAccess::success)
        return false;
    constexpr std::uint8_t track_numbers[] = {0U, 0x01U, 0x02U};
    for (const auto expected_value : track_numbers) {
        if (toc_bus.read8(base + 1U, value) != MemoryAccess::success ||
            value != expected_value) return false;
    }
    if (toc_bus.write8(base + 2U, 0x02U) != MemoryAccess::success ||
        toc_bus.write8(base + 1U, CdromController::command_gettd) != MemoryAccess::success)
        return false;
    constexpr std::uint8_t track_two_time[] = {0U, 0x00U, 0x04U};
    for (const auto expected_value : track_two_time) {
        if (toc_bus.read8(base + 1U, value) != MemoryAccess::success ||
            value != expected_value) return false;
    }
    if (toc_bus.write8(base + 2U, 0x00U) != MemoryAccess::success ||
        toc_bus.write8(base + 1U, CdromController::command_gettd) != MemoryAccess::success)
        return false;
    constexpr std::uint8_t lead_out_time[] = {0U, 0x00U, 0x06U};
    for (const auto expected_value : lead_out_time) {
        if (toc_bus.read8(base + 1U, value) != MemoryAccess::success ||
            value != expected_value) return false;
    }

    // GetlocL reports error 80h when no sector header is available yet.
    PsxBus empty_location_bus{};
    if (empty_location_bus.write8(base, 0U) != MemoryAccess::success ||
        empty_location_bus.write8(base + 1U, CdromController::command_getlocl) !=
            MemoryAccess::success ||
        empty_location_bus.read8(base + 1U, value) != MemoryAccess::success ||
        value != 0x01U ||
        empty_location_bus.read8(base + 1U, value) != MemoryAccess::success ||
        value != 0x80U)
        return false;

    // GetlocL returns the eight-byte header/subheader for the most recent sector.
    PsxBus location_bus{};
    TestCdromSectorSource location_source{};
    location_bus.set_cdrom_sector_source(&location_source);
    if (location_bus.write8(base, 0U) != MemoryAccess::success ||
        location_bus.write8(base + 2U, 0x00U) != MemoryAccess::success ||
        location_bus.write8(base + 2U, 0x02U) != MemoryAccess::success ||
        location_bus.write8(base + 2U, 0x00U) != MemoryAccess::success ||
        location_bus.write8(base + 1U, CdromController::command_setloc) != MemoryAccess::success ||
        location_bus.read8(base + 1U, value) != MemoryAccess::success ||
        location_bus.write8(base + 1U, CdromController::command_read_s) != MemoryAccess::success ||
        location_bus.read8(base + 1U, value) != MemoryAccess::success)
        return false;
    location_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    // Acknowledge the sector-ready INT1 before requesting the INT3 GetlocL response.
    if (location_bus.write8(base, 1U) != MemoryAccess::success ||
        location_bus.write8(base + 3U, 0x01U) != MemoryAccess::success ||
        location_bus.write8(base, 0U) != MemoryAccess::success ||
        location_bus.write8(base + 1U, CdromController::command_getlocl) != MemoryAccess::success)
        return false;
    constexpr std::uint8_t expected_location[] = {
        0x00U, 0x02U, 0x00U, 0x01U, 0xA1U, 0xB2U, 0xC3U, 0xD4U
    };
    for (const auto expected_value : expected_location) {
        if (location_bus.read8(base + 1U, value) != MemoryAccess::success ||
            value != expected_value) return false;
    }

    if (bus.write8(base + 4U, 0U) != MemoryAccess::unmapped ||
        bus.read8(base + 4U, value) != MemoryAccess::unmapped)
        return false;
    bus.reset_devices();
    return bus.read8(base + 2U, value) == MemoryAccess::success && value == 0U;
}
