#include <nemesis/disc/disc_image_track_source.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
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
    const auto fail = [&cleanup](int stage) {
        std::cerr << "[CDROM_STREAM_STAGE " << stage << "]\n";
        cleanup();
        return false;
    };

    const auto bin_path = root / "sector.bin";
    {
        std::ofstream bin(bin_path, std::ios::binary);
        if (!bin) return fail(1);
        for (unsigned sector = 0U; sector < 2U; ++sector) {
            for (unsigned byte = 0U; byte < 2048U; ++byte) {
                bin.put(static_cast<char>((sector * 29U + byte) & 0xFFU));
            }
        }
    }
    const auto cue_path = root / "sector.cue";
    {
        std::ofstream cue(cue_path, std::ios::binary);
        if (!cue) return fail(2);
        cue << "FILE \"sector.bin\" BINARY\n"
               "TRACK 01 MODE1/2048\n"
               "INDEX 01 00:00:00\n";
    }

    auto opened = DiscImage::open(cue_path);
    if (!opened) return fail(3);
    DiscImageTrackSource source(opened.image, 1U);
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
        bus.read8(base + 1U, value) != MemoryAccess::success || value != 0U)
        return fail(4);

    if (bus.write8(base, 1U) != MemoryAccess::success ||
        bus.write8(base + 3U, 0x1FU) != MemoryAccess::success ||
        bus.write8(base, 0U) != MemoryAccess::success ||
        bus.write8(base + 1U, CdromController::command_read_n) != MemoryAccess::success)
        return fail(5);

    if ((bus.interrupts().status() & (1U << 2U)) == 0U ||
        bus.read8(base + 2U, value) != MemoryAccess::success || value != 0x01U)
        return fail(6);
    if (bus.read8(base, value) != MemoryAccess::success || (value & 0x40U) == 0U)
        return fail(7);

    for (unsigned i = 0U; i < 2048U; ++i) {
        if (bus.read8(base + 3U, value) != MemoryAccess::success ||
            value != static_cast<std::uint8_t>(i & 0xFFU)) {
            std::cerr << "[CDROM_STREAM_BYTE " << i << " GOT "
                      << static_cast<unsigned>(value) << "]\n";
            return fail(8);
        }
    }
    if (bus.read8(base, value) != MemoryAccess::success || (value & 0x40U) != 0U)
        return fail(9);
    if (bus.read8(base + 3U, value) != MemoryAccess::success || value != 0U)
        return fail(10);

    cleanup();
    return true;
}
