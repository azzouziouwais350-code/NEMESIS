#include <nemesis/mips/spu_ram.hpp>

#include <array>
#include <cstdint>
#include <iostream>

auto test_spu_ram() -> bool {
    using namespace nemesis::mips;
    SpuRam ram;

    if (ram.bytes().size() != SpuRam::size_bytes ||
        ram.read8(0U) != 0U || ram.read16(0U) != 0U) {
        std::cerr << "[SPU-RAM-TEST] size/zero initialization failed\n";
        return false;
    }

    ram.write16(0x1234U, 0xA1B2U);
    if (ram.read8(0x1234U) != 0xB2U ||
        ram.read8(0x1235U) != 0xA1U ||
        ram.read16(0x1234U) != 0xA1B2U) {
        std::cerr << "[SPU-RAM-TEST] little-endian halfword access failed\n";
        return false;
    }

    ram.write16(static_cast<std::uint32_t>(SpuRam::size_bytes - 1U), 0xC3D4U);
    if (ram.read8(static_cast<std::uint32_t>(SpuRam::size_bytes - 1U)) != 0xD4U ||
        ram.read8(0U) != 0xC3U) {
        std::cerr << "[SPU-RAM-TEST] address wrap failed\n";
        return false;
    }

    const std::array<std::uint8_t, 4U> source{0x10U, 0x20U, 0x30U, 0x40U};
    std::array<std::uint8_t, 4U> destination{};
    ram.write(static_cast<std::uint32_t>(SpuRam::size_bytes - 2U), source);
    ram.read(static_cast<std::uint32_t>(SpuRam::size_bytes - 2U), destination);
    if (destination != source) {
        std::cerr << "[SPU-RAM-TEST] wrapped span transfer failed\n";
        return false;
    }

    ram.clear();
    if (ram.read8(0U) != 0U ||
        ram.read8(static_cast<std::uint32_t>(SpuRam::size_bytes - 1U)) != 0U) {
        std::cerr << "[SPU-RAM-TEST] clear failed\n";
        return false;
    }

    return true;
}
