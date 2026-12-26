#include <nemesis/mips/cdrom_controller.hpp>
#include <nemesis/mips/psx_bus.hpp>
#include <nemesis/mips/cpu_shared_clock_scheduler.hpp>
#include <nemesis/mips/cpu_state.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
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

class TestCdromPioEndpoint final : public nemesis::mips::PioDmaEndpoint {
public:
    [[nodiscard]] auto can_accept_input() const noexcept -> bool override {
        return false;
    }
    auto write_input(std::uint32_t) noexcept -> bool override { return false; }
    [[nodiscard]] auto has_output() const noexcept -> bool override {
        return output_ready && output_index < output_words.size();
    }
    auto read_output(std::uint32_t& word) noexcept -> bool override {
        if (!has_output()) return false;
        word = output_words[output_index++];
        return true;
    }
    std::array<std::uint32_t, 2U> output_words{
        0xA1B2C3D4U, 0xE5F60718U};
    std::size_t output_index{};
    bool output_ready{true};
};

class TestXaSectorSource final : public nemesis::mips::CdromSectorSource {
public:
    auto read_user_data_sector(std::uint32_t lba,
        std::span<std::uint8_t> destination) noexcept -> bool override {
        if (lba != 151U || destination.size() != 2048U) return false;
        ++cpu_reads;
        std::fill(destination.begin(), destination.end(), 0x5AU);
        return true;
    }
    auto read_xa_adpcm_sector(std::uint32_t lba,
        nemesis::mips::XaAdpcmSectorInfo& info,
        std::span<std::uint8_t, 2304U> destination) noexcept -> bool override {
        if (lba != 150U) return false;
        ++xa_reads;
        info = {2U, 3U, 0x64U, 0x01U};
        std::fill(destination.begin(), destination.end(), 0xA5U);
        return true;
    }
    std::uint32_t xa_reads{};
    std::uint32_t cpu_reads{};
};

class TestXaSink final : public nemesis::mips::XaAdpcmSectorSink {
public:
    auto submit_xa_sector(std::uint32_t lba,
        const nemesis::mips::XaAdpcmSectorInfo& info,
        std::span<const std::uint8_t, 2304U> payload) noexcept -> void override {
        ++sectors;
        last_lba = lba;
        last_info = info;
        payload_marker = payload.front();
    }
    std::uint32_t sectors{};
    std::uint32_t last_lba{};
    nemesis::mips::XaAdpcmSectorInfo last_info{};
    std::uint8_t payload_marker{};
    auto set_audio_muted(bool value) noexcept -> void override { muted = value; }
    bool muted{};
};

auto cdrom_test_fail(int line) noexcept -> bool {
    std::fprintf(stderr, "CD-ROM controller regression failed at line %d\n", line);
    return false;
}

auto test_cdrom_controller() -> bool {
    using nemesis::mips::CdromController;
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::PsxBus;

    PsxBus bus{};
    constexpr std::uint32_t base = CdromController::base_address;
    constexpr std::uint32_t irq = 1U << 2U;
    std::uint8_t value = 0U;

    const auto acknowledge_cdrom_irq = [base](PsxBus& target, std::uint8_t mask) {
        return target.write8(base, 1U) == MemoryAccess::success &&
            target.write8(base + 3U, mask) == MemoryAccess::success &&
            target.write8(base, 0U) == MemoryAccess::success;
    };

    if (bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x04U) != MemoryAccess::success ||
        bus.write8(base, 0x00U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_getstat) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    if ((bus.interrupts().status() & irq) == 0U ||
        bus.read8(base + 1U, value) != MemoryAccess::success || value != 0U)
        return cdrom_test_fail(__LINE__);
    if (bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x04U) != MemoryAccess::success ||
        (bus.interrupts().status() & irq) != 0U)
        return cdrom_test_fail(__LINE__);

    // SetMode consumes one parameter. Drain its response before GetParam.
    if (bus.write8(base, 0U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x20U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_setmode) != MemoryAccess::success ||
        bus.read8(base + 1U, value) != MemoryAccess::success || value != 0U)
        return cdrom_test_fail(__LINE__);
    if (bus.write8(base + 1U, CdromController::command_getparam) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    constexpr std::uint8_t expected[] = {0U, 0x20U, 0U, 0U};
    for (const auto expected_value : expected) {
        if (bus.read8(base + 1U, value) != MemoryAccess::success ||
            value != expected_value) return cdrom_test_fail(__LINE__);
    }
    if (bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x04U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);

    // BCD MSF location is validated and retained without converting to absolute LBA.
    if (bus.write8(base, 0U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x12U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x34U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x56U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_setloc) != MemoryAccess::success ||
        bus.read8(base + 1U, value) != MemoryAccess::success || value != 0U)
        return cdrom_test_fail(__LINE__);
    if (bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x04U) != MemoryAccess::success ||
        bus.write8(base, 0x02U) != MemoryAccess::success ||
        bus.read8(base + 3U, value) != MemoryAccess::success || value != 0x04U ||
        bus.write8(base, 0x00U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);

    // Invalid BCD generates INT5, sets the error bit and clears stale parameters.
    if (bus.write8(base, 0U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x1AU) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x00U) != MemoryAccess::success ||
        bus.write8(base + 2U, 0x00U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_setloc) != MemoryAccess::success ||
        bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.read8(base + 3U, value) != MemoryAccess::success || value != 0x10U)
        return cdrom_test_fail(__LINE__);
    if (bus.read8(base + 1U, value) != MemoryAccess::success || value != 0x01U ||
        bus.read8(base + 1U, value) != MemoryAccess::success || value != 0x20U)
        return cdrom_test_fail(__LINE__);

    // ReadN requires a configured sector source and a cycle tick before INT1.
    if (bus.write8(base, 0x00U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_read_n) != MemoryAccess::success ||
        bus.write8(base, 0x01U) != MemoryAccess::success ||
        bus.read8(base + 3U, value) != MemoryAccess::success || value != 0x10U)
        return cdrom_test_fail(__LINE__);

    // ReadS produces INT3 for command acknowledgement before the sector's
    // INT1 data-ready event. If the sector arrives before INT3 is acknowledged,
    // the controller must retain INT1 and expose it immediately after INT3 clear.
    PsxBus irq_order_bus{};
    TestCdromSectorSource irq_order_source{};
    irq_order_bus.set_cdrom_sector_source(&irq_order_source);
    const auto irq_order_write = [&irq_order_bus](std::uint32_t offset,
                                                   std::uint8_t data) {
        return irq_order_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    if (!irq_order_write(0U, 1U) || !irq_order_write(2U, 0x1FU) ||
        !irq_order_write(0U, 0U) ||
        !irq_order_write(2U, 0x00U) || !irq_order_write(2U, 0x02U) ||
        !irq_order_write(2U, 0x00U) ||
        !irq_order_write(1U, CdromController::command_setloc) ||
        irq_order_bus.read8(base + 1U, value) != MemoryAccess::success ||
        irq_order_bus.cdrom().interrupt_flags() != 0x04U ||
        !acknowledge_cdrom_irq(irq_order_bus, 0x04U) ||
        irq_order_bus.cdrom().interrupt_flags() != 0U ||
        !irq_order_write(1U, CdromController::command_read_s) ||
        irq_order_bus.read8(base + 1U, value) != MemoryAccess::success ||
        irq_order_bus.cdrom().interrupt_flags() != 0x04U)
        return cdrom_test_fail(__LINE__);
    irq_order_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (irq_order_source.sectors_read != 1U ||
        irq_order_bus.cdrom().interrupt_flags() != 0x04U ||
        !irq_order_write(3U, 0x80U) ||
        irq_order_bus.cdrom().dma_data_available() != 2048U ||
        !acknowledge_cdrom_irq(irq_order_bus, 0x04U) ||
        irq_order_bus.cdrom().interrupt_flags() != 0x01U ||
        (irq_order_bus.interrupts().status() & irq) == 0U ||
        !acknowledge_cdrom_irq(irq_order_bus, 0x01U) ||
        irq_order_bus.cdrom().interrupt_flags() != 0U ||
        (irq_order_bus.interrupts().status() & irq) != 0U)
        return cdrom_test_fail(__LINE__);
    std::uint32_t irq_order_word = 0U;
    if (!irq_order_bus.cdrom().read_dma_word(irq_order_word) ||
        irq_order_word != 0x96969696U)
        return cdrom_test_fail(__LINE__);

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
        return cdrom_test_fail(__LINE__);
    if (!acknowledge_cdrom_irq(buffered_bus, 0x04U)) return cdrom_test_fail(__LINE__);
    buffered_bus.advance_cpu_cycles(sector_period * 3U);
    if (buffered_source.sectors_read != 3U ||
        !write_cd(0U, 1U) ||
        buffered_bus.read8(base + 3U, value) != MemoryAccess::success ||
        value != 0x01U || !write_cd(0U, 0U) || !write_cd(3U, 0x80U))
        return cdrom_test_fail(__LINE__);
    // The oldest of the two queued sectors (LBA 151) is now BFRD-locked.
    if (buffered_bus.read8(base + 2U, value) != MemoryAccess::success || value != 151U)
        return cdrom_test_fail(__LINE__);
    buffered_bus.advance_cpu_cycles(sector_period * 2U);
    if (buffered_source.sectors_read != 5U) return cdrom_test_fail(__LINE__);
    for (unsigned i = 1U; i < 2048U; ++i) {
        if (buffered_bus.read8(base + 2U, value) != MemoryAccess::success ||
            value != 151U) return cdrom_test_fail(__LINE__);
    }
    // The queue overflow discarded stale unrequested LBA 152; LBA 153 is next.
    if (!write_cd(3U, 0U) || !write_cd(3U, 0x80U) ||
        buffered_bus.read8(base + 2U, value) != MemoryAccess::success ||
        value != 153U)
        return cdrom_test_fail(__LINE__);

    // Replacing a sector source during an active ReadN stream takes effect
    // at the next sector boundary; the completed sector remains accounted to
    // the source that supplied it.
    PsxBus source_replace_bus{};
    TestCdromSectorSource first_source{};
    TestCdromSectorSource replacement_source{};
    source_replace_bus.set_cdrom_sector_source(&first_source);
    const auto write_source_replace = [&source_replace_bus](
        std::uint32_t offset, std::uint8_t data) {
        return source_replace_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    if (!write_source_replace(0U, 0U) || !write_source_replace(2U, 0U) ||
        !write_source_replace(2U, 2U) || !write_source_replace(2U, 0U) ||
        !write_source_replace(1U, CdromController::command_setloc) ||
        source_replace_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !write_source_replace(1U, CdromController::command_read_n) ||
        source_replace_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !acknowledge_cdrom_irq(source_replace_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    source_replace_bus.advance_cpu_cycles(sector_period);
    if (first_source.sectors_read != 1U || replacement_source.sectors_read != 0U)
        return cdrom_test_fail(__LINE__);
    source_replace_bus.set_cdrom_sector_source(&replacement_source);
    source_replace_bus.advance_cpu_cycles(sector_period);
    if (first_source.sectors_read != 1U || replacement_source.sectors_read != 1U)
        return cdrom_test_fail(__LINE__);

    // ReadS is a one-sector command even when the host advances several
    // sector periods at once. The unused elapsed time must not leak into the
    // next ReadS command as an immediate catch-up burst.
    PsxBus single_read_bus{};
    TestCdromSectorSource single_read_source{};
    single_read_bus.set_cdrom_sector_source(&single_read_source);
    const auto single_read_write = [&single_read_bus](
        std::uint32_t offset, std::uint8_t data) {
        return single_read_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    if (!single_read_write(0U, 0U) ||
        !single_read_write(2U, 0x00U) || !single_read_write(2U, 0x02U) ||
        !single_read_write(2U, 0x00U) ||
        !single_read_write(1U, CdromController::command_setloc) ||
        single_read_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !single_read_write(1U, CdromController::command_read_s) ||
        single_read_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !acknowledge_cdrom_irq(single_read_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    single_read_bus.advance_cpu_cycles(sector_period * 3U);
    if (single_read_source.sectors_read != 1U ||
        !single_read_write(3U, 0x80U))
        return cdrom_test_fail(__LINE__);
    for (unsigned i = 0U; i < 2048U; ++i) {
        if (single_read_bus.read8(base + 2U, value) != MemoryAccess::success ||
            value != 150U) return cdrom_test_fail(__LINE__);
    }
    if (!single_read_write(0U, 1U) || !single_read_write(3U, 0x01U) ||
        !single_read_write(0U, 0U) ||
        !single_read_write(1U, CdromController::command_read_s) ||
        single_read_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !acknowledge_cdrom_irq(single_read_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    single_read_bus.advance_cpu_cycles(sector_period);
    if (single_read_source.sectors_read != 2U ||
        !single_read_write(3U, 0x80U) ||
        single_read_bus.read8(base + 2U, value) != MemoryAccess::success ||
        value != 151U)
        return cdrom_test_fail(__LINE__);

    // Sector cadence is invariant to how the shared clock batches cycles:
    // a split advance must preserve the fractional sector accumulator exactly.
    PsxBus split_clock_bus{};
    TestCdromSectorSource split_clock_source{};
    split_clock_bus.set_cdrom_sector_source(&split_clock_source);
    const auto split_clock_write = [&split_clock_bus](
        std::uint32_t offset, std::uint8_t data) {
        return split_clock_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    if (!split_clock_write(0U, 0U) || !split_clock_write(2U, 0x00U) ||
        !split_clock_write(2U, 0x02U) || !split_clock_write(2U, 0x00U) ||
        !split_clock_write(1U, CdromController::command_setloc) ||
        split_clock_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !split_clock_write(1U, CdromController::command_read_n) ||
        split_clock_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !acknowledge_cdrom_irq(split_clock_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    split_clock_bus.advance_cpu_cycles(sector_period - 1U);
    if (split_clock_source.sectors_read != 0U) return cdrom_test_fail(__LINE__);
    split_clock_bus.advance_cpu_cycles(1U);
    if (split_clock_source.sectors_read != 1U) return cdrom_test_fail(__LINE__);
    split_clock_bus.advance_cpu_cycles(sector_period / 3U);
    if (split_clock_source.sectors_read != 1U) return cdrom_test_fail(__LINE__);
    split_clock_bus.advance_cpu_cycles(sector_period - sector_period / 3U);
    if (split_clock_source.sectors_read != 2U) return cdrom_test_fail(__LINE__);

    // GetTN/GetTD read the optional TOC metadata from the configured source.
    PsxBus toc_bus{};
    TestCdromSectorSource toc_source{};
    toc_bus.set_cdrom_sector_source(&toc_source);
    if (toc_bus.write8(base, 0U) != MemoryAccess::success ||
        toc_bus.write8(base + 1U, CdromController::command_gettn) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    constexpr std::uint8_t track_numbers[] = {0U, 0x01U, 0x02U};
    for (const auto expected_value : track_numbers) {
        if (toc_bus.read8(base + 1U, value) != MemoryAccess::success ||
            value != expected_value) return cdrom_test_fail(__LINE__);
    }
    if (toc_bus.write8(base + 2U, 0x02U) != MemoryAccess::success ||
        toc_bus.write8(base + 1U, CdromController::command_gettd) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    constexpr std::uint8_t track_two_time[] = {0U, 0x00U, 0x04U};
    for (const auto expected_value : track_two_time) {
        if (toc_bus.read8(base + 1U, value) != MemoryAccess::success ||
            value != expected_value) return cdrom_test_fail(__LINE__);
    }
    if (toc_bus.write8(base + 2U, 0x00U) != MemoryAccess::success ||
        toc_bus.write8(base + 1U, CdromController::command_gettd) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    constexpr std::uint8_t lead_out_time[] = {0U, 0x00U, 0x06U};
    for (const auto expected_value : lead_out_time) {
        if (toc_bus.read8(base + 1U, value) != MemoryAccess::success ||
            value != expected_value) return cdrom_test_fail(__LINE__);
    }

    // GetTD must also report the first track's start, not only the later
    // track and lead-out boundaries.
    if (toc_bus.write8(base + 2U, 0x01U) != MemoryAccess::success ||
        toc_bus.write8(base + 1U, CdromController::command_gettd) !=
            MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    constexpr std::uint8_t first_track_time[] = {0U, 0x00U, 0x02U};
    for (const auto expected_value : first_track_time) {
        if (toc_bus.read8(base + 1U, value) != MemoryAccess::success ||
            value != expected_value) return cdrom_test_fail(__LINE__);
    }

    // A valid BCD track number absent from the TOC must return INT5 rather
    // than a fabricated MSF position.
    if (toc_bus.write8(base + 2U, 0x03U) != MemoryAccess::success ||
        toc_bus.write8(base + 1U, CdromController::command_gettd) !=
            MemoryAccess::success ||
        toc_bus.cdrom().interrupt_flags() != 0x10U ||
        toc_bus.read8(base + 1U, value) != MemoryAccess::success || value != 0x01U ||
        toc_bus.read8(base + 1U, value) != MemoryAccess::success || value != 0x20U)
        return cdrom_test_fail(__LINE__);

    // GetlocL reports error 80h when no sector header is available yet.
    PsxBus empty_location_bus{};
    if (empty_location_bus.write8(base, 0U) != MemoryAccess::success ||
        empty_location_bus.write8(base + 1U, CdromController::command_getlocl) !=
            MemoryAccess::success ||
        empty_location_bus.read8(base + 1U, value) != MemoryAccess::success ||
        value != 0x01U ||
        empty_location_bus.read8(base + 1U, value) != MemoryAccess::success ||
        value != 0x80U)
        return cdrom_test_fail(__LINE__);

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
        location_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !acknowledge_cdrom_irq(location_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    location_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    // Acknowledge the sector-ready INT1 before requesting the INT3 GetlocL response.
    if (location_bus.write8(base, 1U) != MemoryAccess::success ||
        location_bus.write8(base + 3U, 0x01U) != MemoryAccess::success ||
        location_bus.write8(base, 0U) != MemoryAccess::success ||
        location_bus.write8(base + 1U, CdromController::command_getlocl) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    constexpr std::uint8_t expected_location[] = {
        0x00U, 0x02U, 0x00U, 0x01U, 0xA1U, 0xB2U, 0xC3U, 0xD4U
    };
    for (const auto expected_value : expected_location) {
        if (location_bus.read8(base + 1U, value) != MemoryAccess::success ||
            value != expected_value) return cdrom_test_fail(__LINE__);
    }


    // Matching XA audio/realtime sector is routed to the XA boundary; normal
    // data on the following LBA still reaches the CPU data FIFO.
    PsxBus xa_bus{};
    TestXaSectorSource xa_source{};
    TestXaSink xa_sink{};
    xa_bus.set_cdrom_sector_source(&xa_source);
    xa_bus.set_xa_adpcm_sink(&xa_sink);
    const auto xa_write = [&xa_bus](std::uint32_t offset, std::uint8_t data) {
        return xa_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    if (xa_sink.muted ||
        !xa_write(1U, CdromController::command_mute) ||
        xa_bus.read8(base + 1U, value) != MemoryAccess::success || !xa_sink.muted ||
        !xa_write(1U, CdromController::command_demute) ||
        xa_bus.read8(base + 1U, value) != MemoryAccess::success || xa_sink.muted)
        return cdrom_test_fail(__LINE__);
    if (!xa_write(0U, 0U) || !xa_write(2U, 0x48U) ||
        !xa_write(1U, CdromController::command_setmode) ||
        xa_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !xa_write(2U, 2U) || !xa_write(2U, 3U) ||
        !xa_write(1U, CdromController::command_setfilter) ||
        xa_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !xa_write(2U, 0U) || !xa_write(2U, 2U) || !xa_write(2U, 0U) ||
        !xa_write(1U, CdromController::command_setloc) ||
        xa_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !xa_write(1U, CdromController::command_read_n) ||
        xa_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !acknowledge_cdrom_irq(xa_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    xa_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (xa_source.xa_reads != 1U || xa_sink.sectors != 1U ||
        xa_sink.last_lba != 150U || xa_sink.last_info.file_number != 2U ||
        xa_sink.last_info.channel_number != 3U || xa_sink.payload_marker != 0xA5U ||
        xa_source.cpu_reads != 0U)
        return cdrom_test_fail(__LINE__);
    xa_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (xa_source.cpu_reads != 1U) return cdrom_test_fail(__LINE__);
    if (!xa_write(0U, 0U) || !xa_write(3U, 0x80U) ||
        xa_bus.read8(base + 2U, value) != MemoryAccess::success || value != 0x5AU)
        return cdrom_test_fail(__LINE__);

    // A file/channel mismatch with XA filtering enabled is neither submitted
    // to the sink nor exposed as a CPU data sector.
    PsxBus filtered_bus{};
    TestXaSectorSource filtered_source{};
    TestXaSink filtered_sink{};
    filtered_bus.set_cdrom_sector_source(&filtered_source);
    filtered_bus.set_xa_adpcm_sink(&filtered_sink);
    const auto filtered_write = [&filtered_bus](std::uint32_t offset, std::uint8_t data) {
        return filtered_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    if (!filtered_write(0U, 0U) || !filtered_write(2U, 0x48U) ||
        !filtered_write(1U, CdromController::command_setmode) ||
        filtered_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !filtered_write(2U, 9U) || !filtered_write(2U, 9U) ||
        !filtered_write(1U, CdromController::command_setfilter) ||
        filtered_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !filtered_write(2U, 0U) || !filtered_write(2U, 2U) ||
        !filtered_write(2U, 0U) || !filtered_write(1U, CdromController::command_setloc) ||
        filtered_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !filtered_write(1U, CdromController::command_read_s) ||
        filtered_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !acknowledge_cdrom_irq(filtered_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    filtered_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (filtered_sink.sectors != 0U || filtered_source.cpu_reads != 0U ||
        filtered_bus.cdrom().interrupt_flags() != 0U)
        return cdrom_test_fail(__LINE__);

    // DMA3 advances progressively at the documented BIOS baseline of 24 clocks/word.
    PsxBus dma_bus{};
    TestCdromSectorSource dma_source{};
    dma_bus.set_cdrom_sector_source(&dma_source);
    const auto dma_cd_write = [&dma_bus](std::uint32_t offset, std::uint8_t data) {
        return dma_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    constexpr std::uint32_t dma_madr = 0x1F8010B0U;
    constexpr std::uint32_t dma_bcr = 0x1F8010B4U;
    constexpr std::uint32_t dma_chcr = 0x1F8010B8U;
    constexpr std::uint32_t dma_dpcr = 0x1F8010F0U;
    constexpr std::uint32_t dma_dicr = 0x1F8010F4U;
    constexpr std::uint32_t dma_destination = 0x00002000U;
    if (!dma_cd_write(0U, 0U) || !dma_cd_write(2U, 0x00U) ||
        !dma_cd_write(2U, 0x02U) || !dma_cd_write(2U, 0x00U) ||
        !dma_cd_write(1U, CdromController::command_setloc) ||
        dma_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !dma_cd_write(1U, CdromController::command_read_n) ||
        dma_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !acknowledge_cdrom_irq(dma_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    dma_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (!dma_cd_write(0U, 0U) || !dma_cd_write(3U, 0x80U) ||
        dma_bus.write32(dma_destination, 0xDEADBEEFU) != MemoryAccess::success ||
        dma_bus.write32(dma_destination + 4U, 0xCAFEBABEU) != MemoryAccess::success ||
        dma_bus.write32(dma_dpcr, 0x0765C321U) != MemoryAccess::success ||
        dma_bus.write32(dma_dicr, (1U << 19U) | (1U << 23U)) != MemoryAccess::success ||
        dma_bus.write32(dma_madr, dma_destination) != MemoryAccess::success ||
        dma_bus.write32(dma_bcr, 2U) != MemoryAccess::success ||
        dma_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    std::uint32_t dma_word = 0U;
    if (dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) == 0U)
        return cdrom_test_fail(__LINE__);
    dma_bus.advance_cpu_cycles(
        nemesis::mips::DmaController::cdrom_dma_cycles_per_word - 1U);
    if (dma_bus.read32(dma_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0xDEADBEEFU ||
        dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) == 0U)
        return cdrom_test_fail(__LINE__);
    dma_bus.advance_cpu_cycles(1U);
    if (dma_bus.read32(dma_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0x96969696U ||
        dma_bus.read32(dma_destination + 4U, dma_word) != MemoryAccess::success ||
        dma_word != 0xCAFEBABEU ||
        dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) == 0U ||
        dma_bus.read32(dma_dicr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 27U)) != 0U)
        return cdrom_test_fail(__LINE__);
    dma_bus.advance_cpu_cycles(
        nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    if (dma_bus.read32(dma_destination + 4U, dma_word) != MemoryAccess::success ||
        dma_word != 0x96969696U ||
        dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) != 0U ||
        dma_bus.read32(dma_dicr, dma_word) != MemoryAccess::success ||
        (dma_word & ((1U << 27U) | (1U << 31U))) !=
            ((1U << 27U) | (1U << 31U)) ||
        (dma_bus.interrupts().status() & (1U << 3U)) == 0U)
        return cdrom_test_fail(__LINE__);

    // A transfer longer than one sector pauses on an empty BFRD FIFO and resumes
    // when software requests the next sector; the remaining word count is retained.
    PsxBus starvation_bus{};
    TestCdromSectorSource starvation_source{};
    starvation_bus.set_cdrom_sector_source(&starvation_source);
    const auto starvation_write = [&starvation_bus](std::uint32_t offset,
                                                      std::uint8_t data) {
        return starvation_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    constexpr std::uint32_t starvation_destination = 0x00003000U;
    if (!starvation_write(0U, 0U) || !starvation_write(2U, 0x00U) ||
        !starvation_write(2U, 0x02U) || !starvation_write(2U, 0x00U) ||
        !starvation_write(1U, CdromController::command_setloc) ||
        starvation_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !starvation_write(1U, CdromController::command_read_n) ||
        starvation_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !acknowledge_cdrom_irq(starvation_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    starvation_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (!starvation_write(0U, 0U) || !starvation_write(3U, 0x80U) ||
        starvation_bus.write32(starvation_destination + 512U * 4U,
            0xA5A5A5A5U) != MemoryAccess::success ||
        starvation_bus.write32(dma_dpcr, 0x0765C321U) != MemoryAccess::success ||
        starvation_bus.write32(dma_madr, starvation_destination) != MemoryAccess::success ||
        starvation_bus.write32(dma_bcr, 513U) != MemoryAccess::success ||
        starvation_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    starvation_bus.advance_cpu_cycles(
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    if (starvation_bus.read32(starvation_destination + 511U * 4U, dma_word) !=
            MemoryAccess::success || dma_word != 0x96969696U ||
        starvation_bus.read32(starvation_destination + 512U * 4U, dma_word) !=
            MemoryAccess::success || dma_word != 0xA5A5A5A5U ||
        starvation_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) == 0U)
        return cdrom_test_fail(__LINE__);
    // The next sector arrives while BFRD is disabled and remains queued.
    starvation_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (!starvation_write(3U, 0U) || !starvation_write(3U, 0x80U))
        return cdrom_test_fail(__LINE__);
    starvation_bus.advance_cpu_cycles(
        nemesis::mips::DmaController::cdrom_dma_cycles_per_word - 1U);
    if (starvation_bus.read32(starvation_destination + 512U * 4U, dma_word) !=
            MemoryAccess::success || dma_word != 0xA5A5A5A5U ||
        starvation_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) == 0U)
        return cdrom_test_fail(__LINE__);
    starvation_bus.advance_cpu_cycles(1U);
    if (starvation_bus.read32(starvation_destination + 512U * 4U, dma_word) !=
            MemoryAccess::success || dma_word != 0x97979797U ||
        starvation_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) != 0U)
        return cdrom_test_fail(__LINE__);

    // DEV5_DELAY game profile (00020943h) uses the documented 40-clock
    // DMA3 cadence rather than the BIOS profile's 24 clocks per word.
    PsxBus game_dma_bus{};
    TestCdromSectorSource game_dma_source{};
    game_dma_bus.set_cdrom_sector_source(&game_dma_source);
    const auto game_cd_write = [&game_dma_bus](std::uint32_t offset,
                                                std::uint8_t data) {
        return game_dma_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    constexpr std::uint32_t game_dma_destination = 0x00008000U;
    if (!game_cd_write(0U, 0U) || !game_cd_write(2U, 0x00U) ||
        !game_cd_write(2U, 0x02U) || !game_cd_write(2U, 0x00U) ||
        !game_cd_write(1U, CdromController::command_setloc) ||
        game_dma_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !game_cd_write(1U, CdromController::command_read_n) ||
        game_dma_bus.read8(base + 1U, value) != MemoryAccess::success ||
        !acknowledge_cdrom_irq(game_dma_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (!game_cd_write(0U, 0U) || !game_cd_write(3U, 0x80U) ||
        game_dma_bus.write32(0x1F801018U,
            nemesis::mips::DmaController::cdrom_dev5_game) != MemoryAccess::success ||
        game_dma_bus.write32(game_dma_destination, 0xA5A5A5A5U) !=
            MemoryAccess::success ||
        game_dma_bus.write32(dma_dpcr, 0x0765C321U) != MemoryAccess::success ||
        game_dma_bus.write32(dma_dicr, (1U << 19U) | (1U << 23U)) !=
            MemoryAccess::success ||
        game_dma_bus.write32(dma_madr, game_dma_destination) != MemoryAccess::success ||
        game_dma_bus.write32(dma_bcr, 1U) != MemoryAccess::success ||
        game_dma_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    if (game_dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) == 0U)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(
        nemesis::mips::DmaController::cdrom_dma_game_cycles_per_word - 1U);
    if (game_dma_bus.read32(game_dma_destination, dma_word) !=
            MemoryAccess::success || dma_word != 0xA5A5A5A5U ||
        game_dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) == 0U)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(1U);
    if (game_dma_bus.read32(game_dma_destination, dma_word) !=
            MemoryAccess::success || dma_word != 0x96969696U ||
        game_dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) != 0U ||
        game_dma_bus.read32(dma_dicr, dma_word) != MemoryAccess::success ||
        (dma_word & ((1U << 27U) | (1U << 31U))) !=
            ((1U << 27U) | (1U << 31U)))
        return cdrom_test_fail(__LINE__);

    // DEV5 DMA override: N=2 gives 15 clocks for a 32-bit word on
    // the 8-bit bus, and 7 clocks on the 16-bit bus.
    constexpr std::uint32_t override_destination = 0x00009000U;
    if (game_dma_bus.write32(dma_dicr, 1U << 27U) != MemoryAccess::success ||
        game_dma_bus.write32(0x1F801018U, 0x22000000U) != MemoryAccess::success ||
        game_dma_bus.write32(override_destination, 0xA5A5A5A5U) !=
            MemoryAccess::success ||
        game_dma_bus.write32(dma_madr, override_destination) != MemoryAccess::success ||
        game_dma_bus.write32(dma_bcr, 1U) != MemoryAccess::success ||
        game_dma_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(14U);
    if (game_dma_bus.read32(override_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0xA5A5A5A5U)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(1U);
    if (game_dma_bus.read32(override_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0x96969696U)
        return cdrom_test_fail(__LINE__);

    if (game_dma_bus.write32(dma_dicr, 1U << 27U) != MemoryAccess::success ||
        game_dma_bus.write32(0x1F801018U, 0x22001000U) != MemoryAccess::success ||
        game_dma_bus.write32(override_destination, 0xB6B6B6B6U) !=
            MemoryAccess::success ||
        game_dma_bus.write32(dma_madr, override_destination) != MemoryAccess::success ||
        game_dma_bus.write32(dma_bcr, 1U) != MemoryAccess::success ||
        game_dma_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(6U);
    if (game_dma_bus.read32(override_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0xB6B6B6B6U)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(1U);
    if (game_dma_bus.read32(override_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0x96969696U)
        return cdrom_test_fail(__LINE__);

    // DPCR disable pauses an active DMA3 without consuming its pending word time.
    if (game_dma_bus.write32(dma_dicr, 1U << 27U) != MemoryAccess::success ||
        game_dma_bus.write32(0x1F801018U, 0x22000000U) != MemoryAccess::success ||
        game_dma_bus.write32(override_destination, 0xC7C7C7C7U) !=
            MemoryAccess::success ||
        game_dma_bus.write32(dma_madr, override_destination) != MemoryAccess::success ||
        game_dma_bus.write32(dma_bcr, 1U) != MemoryAccess::success ||
        game_dma_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(5U);
    if (game_dma_bus.write32(dma_dpcr, 0x07654321U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(100U);
    if (game_dma_bus.read32(override_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0xC7C7C7C7U ||
        game_dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) == 0U ||
        game_dma_bus.write32(dma_dpcr, 0x0765C321U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(9U);
    if (game_dma_bus.read32(override_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0xC7C7C7C7U)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(1U);
    if (game_dma_bus.read32(override_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0x96969696U)
        return cdrom_test_fail(__LINE__);

    // Clearing CHCR cancels the in-flight transfer; reset also clears its state.
    if (game_dma_bus.write32(dma_dicr, 1U << 27U) != MemoryAccess::success ||
        game_dma_bus.write32(override_destination, 0xD8D8D8D8U) !=
            MemoryAccess::success ||
        game_dma_bus.write32(dma_madr, override_destination) != MemoryAccess::success ||
        game_dma_bus.write32(dma_bcr, 2U) != MemoryAccess::success ||
        game_dma_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(5U);
    if (game_dma_bus.write32(dma_chcr, 0U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(100U);
    if (game_dma_bus.read32(override_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0xD8D8D8D8U ||
        game_dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) != 0U ||
        game_dma_bus.read32(dma_dicr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 27U)) != 0U)
        return cdrom_test_fail(__LINE__);

    if (game_dma_bus.write32(dma_madr, override_destination) != MemoryAccess::success ||
        game_dma_bus.write32(dma_bcr, 1U) != MemoryAccess::success ||
        game_dma_bus.write32(dma_chcr, 0x11000000U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    game_dma_bus.advance_cpu_cycles(5U);
    game_dma_bus.reset_devices();
    if (game_dma_bus.read32(dma_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) != 0U ||
        game_dma_bus.read32(0x1F801018U, dma_word) != MemoryAccess::success ||
        dma_word != nemesis::mips::DmaController::cdrom_dev5_bios ||
        game_dma_bus.read32(override_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0xD8D8D8D8U)
        return cdrom_test_fail(__LINE__);

    if (bus.write8(base + 4U, 0U) != MemoryAccess::unmapped ||
        bus.read8(base + 4U, value) != MemoryAccess::unmapped)
        return cdrom_test_fail(__LINE__);
    // Runtime DPCR rewrites during an active CD-ROM transfer. DMA3 wins
    // its first ready word, PIO5 takes the next arbitration boundary, then
    // DMA3 reclaims the bus when both requests become ready together.
    {
        PsxBus dynamic_bus{};
        TestCdromSectorSource dynamic_source{};
        TestCdromPioEndpoint dynamic_pio{};
        dynamic_bus.set_cdrom_sector_source(&dynamic_source);
        dynamic_bus.set_pio_dma_endpoint(&dynamic_pio);
        const auto cd_write = [&dynamic_bus](std::uint32_t offset,
                                               std::uint8_t data) {
            return dynamic_bus.write8(CdromController::base_address + offset, data) ==
                MemoryAccess::success;
        };
        constexpr std::uint32_t dma3_madr = 0x1F8010B0U;
        constexpr std::uint32_t dma3_bcr = 0x1F8010B4U;
        constexpr std::uint32_t dma3_chcr = 0x1F8010B8U;
        constexpr std::uint32_t dma5_madr = 0x1F8010D0U;
        constexpr std::uint32_t dma5_bcr = 0x1F8010D4U;
        constexpr std::uint32_t dma5_chcr = 0x1F8010D8U;
        constexpr std::uint32_t cd_destination = 0x0000C000U;
        constexpr std::uint32_t pio_destination = 0x0000C100U;
        constexpr std::uint32_t dpcr_dma3_first = 0x00F08000U;
        constexpr std::uint32_t dpcr_dma5_first = 0x0080F000U;
        if (!cd_write(0U, 0U) || !cd_write(2U, 0x00U) ||
            !cd_write(2U, 0x02U) || !cd_write(2U, 0x00U) ||
            !cd_write(1U, CdromController::command_setloc) ||
            !cd_write(1U, CdromController::command_read_n) ||
            !acknowledge_cdrom_irq(dynamic_bus, 0x04U))
            return cdrom_test_fail(__LINE__);
        dynamic_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
        if (!cd_write(0U, 0U) || !cd_write(3U, 0x80U) ||
            dynamic_bus.write32(0x1F801018U, 0x22000000U) !=
                MemoryAccess::success ||
            dynamic_bus.write32(cd_destination, 0xDEADC0DEU) !=
                MemoryAccess::success ||
            dynamic_bus.write32(cd_destination + 4U, 0xDEADC0DEU) !=
                MemoryAccess::success ||
            dynamic_bus.write32(cd_destination + 8U, 0xDEADC0DEU) !=
                MemoryAccess::success ||
            dynamic_bus.write32(pio_destination, 0xDEADC0DEU) !=
                MemoryAccess::success ||
            dynamic_bus.write32(pio_destination + 4U, 0xDEADC0DEU) !=
                MemoryAccess::success ||
            dynamic_bus.write32(dma3_madr, cd_destination) != MemoryAccess::success ||
            dynamic_bus.write32(dma3_bcr, 3U) != MemoryAccess::success ||
            dynamic_bus.write32(dma3_chcr, 0x11000000U) != MemoryAccess::success ||
            dynamic_bus.write32(dma5_madr, pio_destination) != MemoryAccess::success ||
            dynamic_bus.write32(dma5_bcr, 2U) != MemoryAccess::success ||
            dynamic_bus.write32(dma_dpcr, dpcr_dma3_first) != MemoryAccess::success)
            return cdrom_test_fail(__LINE__);

        // Leave one clock on DMA3's 15-clock DEV5 interval, then make PIO
        // pending. Both requests are eligible at the following arbitration.
        dynamic_bus.advance_cpu_cycles(14U);
        if (dynamic_bus.write32(dma5_chcr, 0x11000000U) !=
                MemoryAccess::success)
            return cdrom_test_fail(__LINE__);
        dynamic_bus.advance_cpu_cycles(1U);
        if (dynamic_bus.read32(cd_destination, dma_word) !=
                MemoryAccess::success || dma_word != 0x96969696U ||
            dynamic_bus.read32(pio_destination, dma_word) !=
                MemoryAccess::success || dma_word != 0xDEADC0DEU)
            return cdrom_test_fail(__LINE__);

        // Reverse priority: PIO5 receives the next available grant.
        if (dynamic_bus.write32(dma_dpcr, dpcr_dma5_first) != MemoryAccess::success)
            return cdrom_test_fail(__LINE__);
        dynamic_bus.advance_cpu_cycles(1U);
        if (dynamic_pio.output_index != 1U ||
            dynamic_bus.read32(pio_destination, dma_word) !=
                MemoryAccess::success || dma_word != 0xA1B2C3D4U)
            return cdrom_test_fail(__LINE__);

        // Hold PIO's second request while DMA3's next word timer matures.
        dynamic_pio.output_ready = false;
        dynamic_bus.advance_cpu_cycles(14U);
        if (dynamic_bus.read32(cd_destination + 4U, dma_word) !=
                MemoryAccess::success || dma_word != 0xDEADC0DEU ||
            dynamic_pio.output_index != 1U)
            return cdrom_test_fail(__LINE__);

        // Restore DMA3 priority just before both requests are ready. The CD
        // word must win this boundary; PIO resumes on the following clock.
        dynamic_pio.output_ready = true;
        if (dynamic_bus.write32(dma_dpcr, dpcr_dma3_first) != MemoryAccess::success)
            return cdrom_test_fail(__LINE__);
        dynamic_bus.advance_cpu_cycles(1U);
        if (dynamic_bus.read32(cd_destination + 4U, dma_word) !=
                MemoryAccess::success || dma_word != 0x96969696U ||
            dynamic_pio.output_index != 1U ||
            dynamic_bus.read32(pio_destination + 4U, dma_word) !=
                MemoryAccess::success || dma_word != 0xDEADC0DEU)
            return cdrom_test_fail(__LINE__);

        // DMA3 is still active with a third word queued. At the next boundary
        // it must beat the pending PIO word under the restored priority.
        dynamic_bus.advance_cpu_cycles(15U);
        if (dynamic_bus.read32(cd_destination + 8U, dma_word) !=
                MemoryAccess::success || dma_word != 0x96969696U ||
            dynamic_pio.output_index != 1U ||
            dynamic_bus.read32(pio_destination + 4U, dma_word) !=
                MemoryAccess::success || dma_word != 0xDEADC0DEU)
            return cdrom_test_fail(__LINE__);
        dynamic_bus.advance_cpu_cycles(1U);
        if (dynamic_pio.output_index != 2U ||
            dynamic_bus.read32(pio_destination + 4U, dma_word) !=
                MemoryAccess::success || dma_word != 0xE5F60718U ||
            dynamic_bus.read32(dma3_chcr, dma_word) != MemoryAccess::success ||
            (dma_word & (1U << 24U)) != 0U ||
            dynamic_bus.read32(dma5_chcr, dma_word) != MemoryAccess::success ||
            (dma_word & (1U << 24U)) != 0U)
            return cdrom_test_fail(__LINE__);
    }

    // Shared-bus arbitration: DMA4 has higher DPCR priority than DMA3.
    // DMA4 owns the first complete 16-word block; DMA3 then uses the bus
    // during the SPU FIFO/DREQ gap before DMA4 receives its next block.
    PsxBus arbitration_bus{};
    TestCdromSectorSource arbitration_source{};
    arbitration_bus.set_cdrom_sector_source(&arbitration_source);
    const auto arbitration_cd_write = [&arbitration_bus](
        std::uint32_t offset, std::uint8_t data) {
        return arbitration_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    constexpr std::uint32_t arbitration_dma3_madr = 0x1F8010B0U;
    constexpr std::uint32_t arbitration_dma3_bcr = 0x1F8010B4U;
    constexpr std::uint32_t arbitration_dma3_chcr = 0x1F8010B8U;
    constexpr std::uint32_t arbitration_dma4_madr = 0x1F8010C0U;
    constexpr std::uint32_t arbitration_dma4_bcr = 0x1F8010C4U;
    constexpr std::uint32_t arbitration_dma4_chcr = 0x1F8010C8U;
    constexpr std::uint32_t arbitration_destination = 0x0000A000U;
    constexpr std::uint32_t arbitration_source_ram = 0x0000B000U;
    if (!arbitration_cd_write(0U, 0U) || !arbitration_cd_write(2U, 0x00U) ||
        !arbitration_cd_write(2U, 0x02U) || !arbitration_cd_write(2U, 0x00U) ||
        !arbitration_cd_write(1U, CdromController::command_setloc) ||
        !arbitration_cd_write(1U, CdromController::command_read_n) ||
        !acknowledge_cdrom_irq(arbitration_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    arbitration_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (!arbitration_cd_write(0U, 0U) || !arbitration_cd_write(3U, 0x80U))
        return cdrom_test_fail(__LINE__);
    for (std::uint32_t i = 0U; i < 32U; ++i) {
        if (arbitration_bus.write32(arbitration_source_ram + i * 4U,
                0x5A000000U + i) != MemoryAccess::success)
            return cdrom_test_fail(__LINE__);
    }
    if (arbitration_bus.write16(0x1F801DA6U, 2U) != MemoryAccess::success ||
        arbitration_bus.write16(0x1F801DACU, 0x0004U) != MemoryAccess::success ||
        arbitration_bus.write16(0x1F801DAAU, 0x0020U) != MemoryAccess::success ||
        // DMA3: priority 7, enabled. DMA4: priority 0, enabled.
        arbitration_bus.write32(dma_dpcr, 0x0008F000U) != MemoryAccess::success ||
        arbitration_bus.write32(arbitration_dma3_madr, arbitration_destination) !=
            MemoryAccess::success ||
        arbitration_bus.write32(arbitration_dma3_bcr, 1U) != MemoryAccess::success ||
        arbitration_bus.write32(arbitration_dma3_chcr, 0x11000000U) !=
            MemoryAccess::success ||
        arbitration_bus.write32(arbitration_dma4_madr, arbitration_source_ram) !=
            MemoryAccess::success ||
        arbitration_bus.write32(arbitration_dma4_bcr, 0x00020010U) !=
            MemoryAccess::success ||
        arbitration_bus.write32(arbitration_dma4_chcr, 0x01000201U) !=
            MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    arbitration_bus.advance_cpu_cycles(220U);
    if (arbitration_bus.read32(arbitration_destination, dma_word) !=
            MemoryAccess::success || dma_word != 0U ||
        arbitration_bus.read32(arbitration_dma4_madr, dma_word) !=
            MemoryAccess::success || dma_word != arbitration_source_ram + 64U ||
        arbitration_bus.read32(arbitration_dma4_bcr, dma_word) !=
            MemoryAccess::success || dma_word != 0x00010010U)
        return cdrom_test_fail(__LINE__);
    // The lower-priority CD-ROM request is granted during the SPU inter-block wait.
    arbitration_bus.advance_cpu_cycles(
        nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    if (arbitration_bus.read32(arbitration_destination, dma_word) !=
            MemoryAccess::success || dma_word != 0x96969696U ||
        arbitration_bus.read32(arbitration_dma4_madr, dma_word) !=
            MemoryAccess::success || dma_word != arbitration_source_ram + 64U)
        return cdrom_test_fail(__LINE__);
    // The SPU request matures while DMA3 is using the bus; DMA4 then wins again.
    arbitration_bus.advance_cpu_cycles(1160U);
    if (arbitration_bus.read32(arbitration_dma4_madr, dma_word) !=
            MemoryAccess::success || dma_word != arbitration_source_ram + 128U ||
        arbitration_bus.read32(arbitration_dma4_chcr, dma_word) !=
            MemoryAccess::success || (dma_word & (1U << 24U)) != 0U ||
        arbitration_bus.read32(arbitration_dma3_chcr, dma_word) !=
            MemoryAccess::success || (dma_word & (1U << 24U)) != 0U)
        return cdrom_test_fail(__LINE__);

    // Reverse priority order: DMA3 outranks DMA4 and receives its word grant first.
    PsxBus reverse_bus{};
    TestCdromSectorSource reverse_source{};
    reverse_bus.set_cdrom_sector_source(&reverse_source);
    const auto reverse_cd_write = [&reverse_bus](
        std::uint32_t offset, std::uint8_t data) {
        return reverse_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    if (!reverse_cd_write(0U, 0U) || !reverse_cd_write(2U, 0x00U) ||
        !reverse_cd_write(2U, 0x02U) || !reverse_cd_write(2U, 0x00U) ||
        !reverse_cd_write(1U, CdromController::command_setloc) ||
        !reverse_cd_write(1U, CdromController::command_read_n) ||
        !acknowledge_cdrom_irq(reverse_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    reverse_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (!reverse_cd_write(0U, 0U) || !reverse_cd_write(3U, 0x80U))
        return cdrom_test_fail(__LINE__);
    for (std::uint32_t i = 0U; i < 32U; ++i) {
        if (reverse_bus.write32(arbitration_source_ram + i * 4U,
                0x6B000000U + i) != MemoryAccess::success)
            return cdrom_test_fail(__LINE__);
    }
    if (reverse_bus.write16(0x1F801DA6U, 2U) != MemoryAccess::success ||
        reverse_bus.write16(0x1F801DACU, 0x0004U) != MemoryAccess::success ||
        reverse_bus.write16(0x1F801DAAU, 0x0020U) != MemoryAccess::success ||
        // DMA3: priority 0, enabled. DMA4: priority 7, enabled.
        reverse_bus.write32(dma_dpcr, 0x000F8000U) != MemoryAccess::success ||
        reverse_bus.write32(arbitration_dma3_madr, arbitration_destination) !=
            MemoryAccess::success ||
        reverse_bus.write32(arbitration_dma3_bcr, 1U) != MemoryAccess::success ||
        reverse_bus.write32(arbitration_dma3_chcr, 0x11000000U) !=
            MemoryAccess::success ||
        reverse_bus.write32(arbitration_dma4_madr, arbitration_source_ram) !=
            MemoryAccess::success ||
        reverse_bus.write32(arbitration_dma4_bcr, 0x00020010U) !=
            MemoryAccess::success ||
        reverse_bus.write32(arbitration_dma4_chcr, 0x01000201U) !=
            MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    reverse_bus.advance_cpu_cycles(
        nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    if (reverse_bus.read32(arbitration_destination, dma_word) !=
            MemoryAccess::success || dma_word != 0x96969696U ||
        reverse_bus.read32(arbitration_dma3_chcr, dma_word) !=
            MemoryAccess::success || (dma_word & (1U << 24U)) != 0U ||
        reverse_bus.read32(arbitration_dma4_madr, dma_word) !=
            MemoryAccess::success || dma_word != arbitration_source_ram)
        return cdrom_test_fail(__LINE__);
    reverse_bus.advance_cpu_cycles(196U);
    if (reverse_bus.read32(arbitration_dma4_madr, dma_word) !=
            MemoryAccess::success || dma_word != arbitration_source_ram)
        return cdrom_test_fail(__LINE__);
    reverse_bus.advance_cpu_cycles(24U);
    if (reverse_bus.read32(arbitration_dma4_madr, dma_word) !=
            MemoryAccess::success || dma_word != arbitration_source_ram + 64U ||
        reverse_bus.read32(arbitration_dma4_bcr, dma_word) !=
            MemoryAccess::success || dma_word != 0x00010010U)
        return cdrom_test_fail(__LINE__);

    // DMA3 FIFO starvation must release its bus grant. DMA3 is higher
    // priority, but after its 512-word FIFO empties, DMA4 can complete a block.
    PsxBus starvation_arbiter_bus{};
    TestCdromSectorSource starvation_arbiter_source{};
    starvation_arbiter_bus.set_cdrom_sector_source(&starvation_arbiter_source);
    const auto starvation_arbiter_cd_write = [&starvation_arbiter_bus](
        std::uint32_t offset, std::uint8_t data) {
        return starvation_arbiter_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    if (!starvation_arbiter_cd_write(0U, 0U) ||
        !starvation_arbiter_cd_write(2U, 0x00U) ||
        !starvation_arbiter_cd_write(2U, 0x02U) ||
        !starvation_arbiter_cd_write(2U, 0x00U) ||
        !starvation_arbiter_cd_write(1U, CdromController::command_setloc) ||
        !starvation_arbiter_cd_write(1U, CdromController::command_read_n) ||
        !acknowledge_cdrom_irq(starvation_arbiter_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    starvation_arbiter_bus.advance_cpu_cycles(
        CdromController::normal_sector_period_cycles);
    if (!starvation_arbiter_cd_write(0U, 0U) ||
        !starvation_arbiter_cd_write(3U, 0x80U))
        return cdrom_test_fail(__LINE__);
    for (std::uint32_t i = 0U; i < 32U; ++i) {
        if (starvation_arbiter_bus.write32(arbitration_source_ram + i * 4U,
                0x7C000000U + i) != MemoryAccess::success)
            return cdrom_test_fail(__LINE__);
    }
    if (starvation_arbiter_bus.write16(0x1F801DA6U, 2U) != MemoryAccess::success ||
        starvation_arbiter_bus.write16(0x1F801DACU, 0x0004U) != MemoryAccess::success ||
        starvation_arbiter_bus.write16(0x1F801DAAU, 0x0020U) != MemoryAccess::success ||
        starvation_arbiter_bus.write32(dma_dpcr, 0x000F8000U) != MemoryAccess::success ||
        starvation_arbiter_bus.write32(arbitration_dma3_madr, arbitration_destination) !=
            MemoryAccess::success ||
        starvation_arbiter_bus.write32(arbitration_dma3_bcr, 513U) !=
            MemoryAccess::success ||
        starvation_arbiter_bus.write32(arbitration_dma3_chcr, 0x11000000U) !=
            MemoryAccess::success ||
        starvation_arbiter_bus.write32(arbitration_dma4_madr, arbitration_source_ram) !=
            MemoryAccess::success ||
        starvation_arbiter_bus.write32(arbitration_dma4_bcr, 0x00020010U) !=
            MemoryAccess::success ||
        starvation_arbiter_bus.write32(arbitration_dma4_chcr, 0x01000201U) !=
            MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    starvation_arbiter_bus.advance_cpu_cycles(
        512U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word);
    if (starvation_arbiter_bus.read32(arbitration_dma3_chcr, dma_word) !=
            MemoryAccess::success || (dma_word & (1U << 24U)) == 0U ||
        starvation_arbiter_bus.read32(arbitration_dma4_madr, dma_word) !=
            MemoryAccess::success || dma_word != arbitration_source_ram)
        return cdrom_test_fail(__LINE__);
    starvation_arbiter_bus.advance_cpu_cycles(220U);
    if (starvation_arbiter_bus.read32(arbitration_dma3_chcr, dma_word) !=
            MemoryAccess::success || (dma_word & (1U << 24U)) == 0U ||
        starvation_arbiter_bus.read32(arbitration_dma4_madr, dma_word) !=
            MemoryAccess::success || dma_word != arbitration_source_ram + 64U)
        return cdrom_test_fail(__LINE__);

    // Clearing DPCR while DMA3 owns a partial word releases the bus;
    // re-enabling it resumes the same word without restarting its transfer.
    PsxBus pause_bus{};
    TestCdromSectorSource pause_source{};
    pause_bus.set_cdrom_sector_source(&pause_source);
    const auto pause_cd_write = [&pause_bus](
        std::uint32_t offset, std::uint8_t data) {
        return pause_bus.write8(CdromController::base_address + offset, data) ==
            MemoryAccess::success;
    };
    constexpr std::uint32_t pause_destination = 0x0000C000U;
    if (!pause_cd_write(0U, 0U) || !pause_cd_write(2U, 0x00U) ||
        !pause_cd_write(2U, 0x02U) || !pause_cd_write(2U, 0x00U) ||
        !pause_cd_write(1U, CdromController::command_setloc) ||
        !pause_cd_write(1U, CdromController::command_read_n) ||
        !acknowledge_cdrom_irq(pause_bus, 0x04U))
        return cdrom_test_fail(__LINE__);
    pause_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
    if (!pause_cd_write(0U, 0U) || !pause_cd_write(3U, 0x80U) ||
        pause_bus.write32(dma_dpcr, 1U << 15U) != MemoryAccess::success ||
        pause_bus.write32(arbitration_dma3_madr, pause_destination) !=
            MemoryAccess::success ||
        pause_bus.write32(arbitration_dma3_bcr, 1U) != MemoryAccess::success ||
        pause_bus.write32(arbitration_dma3_chcr, 0x11000000U) !=
            MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    pause_bus.advance_cpu_cycles(12U);
    if (pause_bus.read32(pause_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0U)
        return cdrom_test_fail(__LINE__);
    if (pause_bus.write32(dma_dpcr, 0U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    pause_bus.advance_cpu_cycles(100U);
    if (pause_bus.read32(pause_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0U ||
        pause_bus.read32(arbitration_dma3_chcr, dma_word) != MemoryAccess::success ||
        (dma_word & (1U << 24U)) == 0U)
        return cdrom_test_fail(__LINE__);
    if (pause_bus.write32(dma_dpcr, 1U << 15U) != MemoryAccess::success)
        return cdrom_test_fail(__LINE__);
    pause_bus.advance_cpu_cycles(11U);
    if (pause_bus.read32(pause_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0U)
        return cdrom_test_fail(__LINE__);
    pause_bus.advance_cpu_cycles(1U);
    if (pause_bus.read32(pause_destination, dma_word) != MemoryAccess::success ||
        dma_word != 0x96969696U)
        return cdrom_test_fail(__LINE__);

    // DMA3/CD-ROM transfer clock differential: a direct-bus reference and
    // the shared scheduler advance independent but identical sector/DMA
    // fixtures one CPU cycle at a time. Compare all timer/IRQ state, DMA
    // registers, CD-ROM FIFO progress, and destination RAM at every boundary.
    {
        using nemesis::mips::CpuSharedClockScheduler;
        using nemesis::mips::CpuState;
        using nemesis::mips::TimerController;

        PsxBus direct_bus{};
        PsxBus scheduled_bus{};
        TestCdromSectorSource direct_source{};
        TestCdromSectorSource scheduled_source{};
        direct_bus.set_cdrom_sector_source(&direct_source);
        scheduled_bus.set_cdrom_sector_source(&scheduled_source);
        CpuState direct_cpu{};
        CpuState scheduled_cpu{};
        CpuSharedClockScheduler scheduler{};
        constexpr std::uint32_t cdrom_base = CdromController::base_address;
        constexpr std::uint32_t dma3_madr = 0x1F8010B0U;
        constexpr std::uint32_t dma3_bcr = 0x1F8010B4U;
        constexpr std::uint32_t dma3_chcr = 0x1F8010B8U;
        constexpr std::uint32_t dma_dpcr_address = 0x1F8010F0U;
        constexpr std::uint32_t dma_dicr_address = 0x1F8010F4U;
        constexpr std::uint32_t destination = 0x0000D000U;
        constexpr std::array<std::uint32_t, 3U> timer_bases{
            TimerController::base_address,
            TimerController::base_address + TimerController::timer_stride,
            TimerController::base_address + 2U * TimerController::timer_stride};
        constexpr std::uint16_t timer_irq_mode =
            TimerController::mode_irq_target | TimerController::mode_irq_repeat;
        constexpr std::uint16_t timer_irq_mask = static_cast<std::uint16_t>(
            TimerController::irq_line_base |
            (TimerController::irq_line_base << 1U) |
            (TimerController::irq_line_base << 2U));

        const auto configure_cdrom = [&](PsxBus& target) {
            return target.write8(cdrom_base, 0U) == MemoryAccess::success &&
                target.write8(cdrom_base + 2U, 0x00U) == MemoryAccess::success &&
                target.write8(cdrom_base + 2U, 0x02U) == MemoryAccess::success &&
                target.write8(cdrom_base + 2U, 0x00U) == MemoryAccess::success &&
                target.write8(cdrom_base + 1U, CdromController::command_setloc) ==
                    MemoryAccess::success &&
                target.read8(cdrom_base + 1U, value) == MemoryAccess::success &&
                target.write8(cdrom_base + 1U, CdromController::command_read_n) ==
                    MemoryAccess::success &&
                target.read8(cdrom_base + 1U, value) == MemoryAccess::success &&
                target.write8(cdrom_base, 1U) == MemoryAccess::success &&
                target.write8(cdrom_base + 3U, 0x04U) == MemoryAccess::success &&
                target.write8(cdrom_base, 0U) == MemoryAccess::success;
        };
        if (!configure_cdrom(direct_bus) || !configure_cdrom(scheduled_bus))
            return cdrom_test_fail(__LINE__);

        direct_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
        scheduled_bus.advance_cpu_cycles(CdromController::normal_sector_period_cycles);
        if (direct_source.sectors_read != 1U || scheduled_source.sectors_read != 1U ||
            direct_bus.cdrom().dma_data_available() != 0U ||
            scheduled_bus.cdrom().dma_data_available() != 0U)
            return cdrom_test_fail(__LINE__);

        const auto arm_dma_and_timers = [&](PsxBus& target) {
            if (target.write8(cdrom_base, 0U) != MemoryAccess::success ||
                target.write8(cdrom_base + 3U, 0x80U) != MemoryAccess::success ||
                target.write32(destination, 0xDEADBEEFU) != MemoryAccess::success ||
                target.write32(destination + 4U, 0xCAFEBABEU) != MemoryAccess::success ||
                target.write32(dma_dpcr_address, 0x0765C321U) != MemoryAccess::success ||
                target.write32(dma_dicr_address, (1U << 19U) | (1U << 23U)) !=
                    MemoryAccess::success ||
                target.write32(dma3_madr, destination) != MemoryAccess::success ||
                target.write32(dma3_bcr, 2U) != MemoryAccess::success)
                return cdrom_test_fail(__LINE__);
            target.interrupts().write_mask(timer_irq_mask);
            for (const auto timer_base : timer_bases) {
                if (target.write16(timer_base + 4U, timer_irq_mode) !=
                        MemoryAccess::success ||
                    target.write16(timer_base + 8U, 10U) != MemoryAccess::success)
                    return cdrom_test_fail(__LINE__);
            }
            return target.write32(dma3_chcr, 0x11000000U) == MemoryAccess::success;
        };
        if (!arm_dma_and_timers(direct_bus) || !arm_dma_and_timers(scheduled_bus))
            return cdrom_test_fail(__LINE__);

        constexpr std::uint32_t cause_ip2 = 1U << 10U;
        const auto synchronize_direct_irq = [&]() noexcept {
            auto cause = direct_cpu.read_cop0(13U);
            if (direct_bus.interrupts().pending()) cause |= cause_ip2;
            else cause &= ~cause_ip2;
            direct_cpu.write_cop0(13U, cause);
        };
        const auto synchronize_scheduled_irq = [&]() noexcept {
            auto cause = scheduled_cpu.read_cop0(13U);
            if (scheduled_bus.interrupts().pending()) cause |= cause_ip2;
            else cause &= ~cause_ip2;
            scheduled_cpu.write_cop0(13U, cause);
        };
        const auto states_match = [&]() {
            std::uint32_t direct_madr = 0U, scheduled_madr = 0U;
            std::uint32_t direct_bcr = 0U, scheduled_bcr = 0U;
            std::uint32_t direct_chcr = 0U, scheduled_chcr = 0U;
            std::uint32_t direct_dicr = 0U, scheduled_dicr = 0U;
            std::uint32_t direct_first = 0U, scheduled_first = 0U;
            std::uint32_t direct_second = 0U, scheduled_second = 0U;
            if (direct_bus.read32(dma3_madr, direct_madr) != MemoryAccess::success ||
                scheduled_bus.read32(dma3_madr, scheduled_madr) != MemoryAccess::success ||
                direct_bus.read32(dma3_bcr, direct_bcr) != MemoryAccess::success ||
                scheduled_bus.read32(dma3_bcr, scheduled_bcr) != MemoryAccess::success ||
                direct_bus.read32(dma3_chcr, direct_chcr) != MemoryAccess::success ||
                scheduled_bus.read32(dma3_chcr, scheduled_chcr) != MemoryAccess::success ||
                direct_bus.read32(dma_dicr_address, direct_dicr) != MemoryAccess::success ||
                scheduled_bus.read32(dma_dicr_address, scheduled_dicr) != MemoryAccess::success ||
                direct_bus.read32(destination, direct_first) != MemoryAccess::success ||
                scheduled_bus.read32(destination, scheduled_first) != MemoryAccess::success ||
                direct_bus.read32(destination + 4U, direct_second) != MemoryAccess::success ||
                scheduled_bus.read32(destination + 4U, scheduled_second) != MemoryAccess::success ||
                direct_madr != scheduled_madr || direct_bcr != scheduled_bcr ||
                direct_chcr != scheduled_chcr || direct_dicr != scheduled_dicr ||
                direct_first != scheduled_first || direct_second != scheduled_second ||
                direct_bus.cdrom().status() != scheduled_bus.cdrom().status() ||
                direct_bus.cdrom().interrupt_flags() != scheduled_bus.cdrom().interrupt_flags() ||
                direct_bus.cdrom().dma_data_available() !=
                    scheduled_bus.cdrom().dma_data_available() ||
                direct_bus.interrupts().status() != scheduled_bus.interrupts().status() ||
                direct_bus.interrupts().pending() != scheduled_bus.interrupts().pending() ||
                direct_bus.dma_bus_owned() != scheduled_bus.dma_bus_owned() ||
                direct_bus.cpu_bus_available() != scheduled_bus.cpu_bus_available() ||
                (scheduled_cpu.read_cop0(13U) & cause_ip2) !=
                    (direct_cpu.read_cop0(13U) & cause_ip2))
                return cdrom_test_fail(__LINE__);
            for (const auto timer_base : timer_bases) {
                std::uint16_t direct_counter = 0U, scheduled_counter = 0U;
                std::uint16_t direct_mode = 0U, scheduled_mode = 0U;
                if (direct_bus.timers().read16(timer_base, direct_counter) !=
                        MemoryAccess::success ||
                    scheduled_bus.timers().read16(timer_base, scheduled_counter) !=
                        MemoryAccess::success ||
                    direct_bus.timers().read16(timer_base + 4U, direct_mode) !=
                        MemoryAccess::success ||
                    scheduled_bus.timers().read16(timer_base + 4U, scheduled_mode) !=
                        MemoryAccess::success ||
                    direct_counter != scheduled_counter || direct_mode != scheduled_mode)
                    return cdrom_test_fail(__LINE__);
            }
            return true;
        };

        // Advance the direct reference and scheduler in lockstep. The
        // synchronizer is deliberately called on both paths at every edge.
        for (std::uint32_t cycle = 0U; cycle <
                2U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word; ++cycle) {
            direct_bus.advance_cpu_cycles(1U);
            synchronize_direct_irq();
            if (!scheduler.advance_cycles(
                    scheduled_bus, scheduled_cpu, 1U, synchronize_scheduled_irq) ||
                !states_match())
                return cdrom_test_fail(__LINE__);
        }
        std::uint32_t final_chcr = 0U;
        std::uint32_t final_dicr = 0U;
        std::uint32_t first_word = 0U, second_word = 0U;
        if (direct_bus.read32(dma3_chcr, final_chcr) != MemoryAccess::success ||
            direct_bus.read32(dma_dicr_address, final_dicr) != MemoryAccess::success ||
            direct_bus.read32(destination, first_word) != MemoryAccess::success ||
            direct_bus.read32(destination + 4U, second_word) != MemoryAccess::success ||
            (final_chcr & (1U << 24U)) != 0U ||
            (final_dicr & ((1U << 27U) | (1U << 31U))) !=
                ((1U << 27U) | (1U << 31U)) ||
            first_word != 0x96969696U || second_word != 0x96969696U ||
            (direct_bus.interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            (scheduled_bus.interrupts().status() & timer_irq_mask) != timer_irq_mask ||
            !direct_bus.interrupts().pending() || !scheduled_bus.interrupts().pending() ||
            (direct_cpu.read_cop0(13U) & cause_ip2) == 0U ||
            (scheduled_cpu.read_cop0(13U) & cause_ip2) == 0U ||
            direct_bus.cdrom().dma_data_available() != 2040U ||
            scheduler.ledger().total_cycles !=
                2U * nemesis::mips::DmaController::cdrom_dma_cycles_per_word ||
            scheduler.ledger().bus_cycles != scheduler.ledger().total_cycles ||
            scheduler.ledger().hilo_cycles != scheduler.ledger().total_cycles ||
            scheduler.ledger().irq_sync_points != scheduler.ledger().total_cycles)
            return cdrom_test_fail(__LINE__);
    }

    bus.reset_devices();
    return bus.read8(base + 2U, value) == MemoryAccess::success && value == 0U;
}
