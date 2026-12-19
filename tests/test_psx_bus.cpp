#include <nemesis/mips/psx_bus.hpp>

#include <cstdint>

auto test_psx_bus() -> bool {
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::PsxBus;

    PsxBus bus{};
    constexpr std::uint32_t ram = 0x80012000U;
    constexpr std::uint32_t vblank = 1U << 0U;
    constexpr std::uint32_t gpu = 1U << 1U;

    if (bus.write32(ram, 0x12345678U) != MemoryAccess::success) return false;
    std::uint32_t word = 0U;
    if (bus.read32(0x00012000U, word) != MemoryAccess::success ||
        word != 0x12345678U) return false;

    // Scratchpad is visible in KUSEG/KSEG0, but not through KSEG1.
    if (bus.write32(0x9F800000U, 0xAABBCCDDU) != MemoryAccess::success) return false;
    if (bus.read32(0x1F800000U, word) != MemoryAccess::success ||
        word != 0xAABBCCDDU) return false;
    if (bus.read32(0xBF800000U, word) != MemoryAccess::unmapped) return false;

    // I_STAT and I_MASK are reachable through KUSEG, KSEG0 and KSEG1 aliases.
    if (bus.write32(0x1F801070U, 0xFFFFFFFFU) != MemoryAccess::success) return false;
    if (bus.read32(0x9F801070U, word) != MemoryAccess::success || word != 0U)
        return false;
    if (bus.write32(0xBF801074U, gpu) != MemoryAccess::success) return false;
    bus.interrupts().request(vblank | gpu);
    if (bus.read32(0x1F801074U, word) != MemoryAccess::success || word != gpu)
        return false;
    if (!bus.interrupts().pending()) return false;

    // I_STAT is write-zero-to-clear; keep GPU and clear VBlank.
    if (bus.write16(0x9F801070U, static_cast<std::uint16_t>(~vblank)) !=
        MemoryAccess::success) return false;
    if (bus.read16(0xBF801070U, half) != MemoryAccess::success || half != gpu)
        return false;

    // Device registers require their native 32-bit access width.
    std::uint8_t byte = 0U;
    std::uint16_t half = 0U;
    if (bus.read8(0x1F801070U, byte) != MemoryAccess::unmapped) return false;
    if (bus.read32(0x1F801070U, word) != MemoryAccess::unmapped) return false;
    if (bus.write8(0x1F801070U, 0U) != MemoryAccess::unmapped) return false;
    if (bus.write32(0x1F801070U, 0U) != MemoryAccess::unmapped) return false;

    // Unknown I/O registers and BIOS are not fabricated.
    if (bus.read32(0x1F801080U, word) != MemoryAccess::unmapped) return false;
    if (bus.read32(0xBFC00000U, word) != MemoryAccess::unmapped) return false;

    bus.reset_devices();
    return bus.read16(0x1F801070U, half) == MemoryAccess::success &&
        half == 0U && !bus.interrupts().pending();
}
