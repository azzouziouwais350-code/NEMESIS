#include <nemesis/mips/psx_bus.hpp>

#include <cstdint>

auto test_psx_bus() -> bool {
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::PsxBus;

    PsxBus bus{};
    constexpr std::uint32_t ram = 0x80012000U;
    constexpr std::uint16_t vblank = 1U << 0U;
    constexpr std::uint16_t gpu = 1U << 1U;

    if (bus.write32(ram, 0x12345678U) != MemoryAccess::success) return false;
    std::uint32_t word = 0U;
    if (bus.read32(0x00012000U, word) != MemoryAccess::success ||
        word != 0x12345678U) return false;

    // Scratchpad is visible in KUSEG/KSEG0, but not through KSEG1.
    if (bus.write32(0x9F800000U, 0xAABBCCDDU) != MemoryAccess::success) return false;
    if (bus.read32(0x1F800000U, word) != MemoryAccess::success ||
        word != 0xAABBCCDDU) return false;
    if (bus.read32(0xBF800000U, word) != MemoryAccess::unmapped) return false;

    // I_STAT and I_MASK are 16-bit registers reachable through all direct aliases.
    if (bus.write16(0x1F801070U, 0xFFFFU) != MemoryAccess::success) return false;
    std::uint16_t half = 0U;
    if (bus.read16(0x9F801070U, half) != MemoryAccess::success || half != 0U)
        return false;
    if (bus.write16(0xBF801074U, gpu) != MemoryAccess::success) return false;
    bus.interrupts().request(static_cast<std::uint32_t>(vblank | gpu));
    if (bus.read16(0x1F801074U, half) != MemoryAccess::success || half != gpu)
        return false;
    if (!bus.interrupts().pending()) return false;

    // I_STAT is write-zero-to-clear; keep GPU and clear VBlank.
    if (bus.write16(0x9F801070U, static_cast<std::uint16_t>(~vblank)) !=
        MemoryAccess::success) return false;
    if (bus.read16(0xBF801070U, half) != MemoryAccess::success || half != gpu)
        return false;

    // Register width is 16 bits: byte and word accesses must fail.
    std::uint8_t byte = 0U;
    if (bus.read8(0x1F801070U, byte) != MemoryAccess::unmapped) return false;
    if (bus.read32(0x1F801070U, word) != MemoryAccess::unmapped) return false;
    if (bus.write8(0x1F801070U, 0U) != MemoryAccess::unmapped) return false;
    if (bus.write32(0x1F801070U, 0U) != MemoryAccess::unmapped) return false;

    // GP0/GPUREAD share the 1F801810h port. CPU writes stream an A0h
    // upload; C0h then exposes packed VRAM pixels through GPUREAD reads.
    nemesis::mips::PsxGpu gpu{};
    PsxBus gpu_bus{&gpu};
    constexpr std::uint32_t gp0 = 0x1F801810U;
    if (gpu_bus.write32(gp0, 0xA0000000U) != MemoryAccess::success ||
        gpu_bus.write32(gp0, (12U << 16U) | 300U) != MemoryAccess::success ||
        gpu_bus.write32(gp0, (1U << 16U) | 3U) != MemoryAccess::success ||
        gpu_bus.write32(gp0, 0xBEEFCAFEU) != MemoryAccess::success ||
        gpu_bus.write32(gp0, 0xDEAD1234U) != MemoryAccess::success)
        return false;
    if (gpu_bus.write32(gp0, 0xC0000000U) != MemoryAccess::success ||
        gpu_bus.write32(gp0, (12U << 16U) | 300U) != MemoryAccess::success ||
        gpu_bus.write32(gp0, (1U << 16U) | 3U) != MemoryAccess::success)
        return false;
    if (gpu_bus.read32(gp0, word) != MemoryAccess::success ||
        word != 0xBEEFCAFEU) return false;
    if (gpu_bus.read32(gp0, word) != MemoryAccess::success ||
        (word & 0xFFFFU) != 0x1234U) return false;
    if (gpu_bus.read32(gp0, word) != MemoryAccess::unmapped) return false;

    // Without an attached GPU, GP0 and GPUREAD remain explicitly unmapped.
    if (bus.write32(gp0, 0U) != MemoryAccess::unmapped ||
        bus.read32(gp0, word) != MemoryAccess::unmapped) return false;

    // DMA registers are mapped as aligned 32-bit registers; unrelated I/O
    // registers and BIOS remain unmapped rather than returning fabricated data.
    if (bus.read32(0x1F801080U, word) != MemoryAccess::success || word != 0U)
        return false;
    if (bus.read32(0x1F801100U, word) != MemoryAccess::unmapped) return false;
    if (bus.read32(0xBFC00000U, word) != MemoryAccess::unmapped) return false;

    bus.reset_devices();
    return bus.read16(0x1F801070U, half) == MemoryAccess::success &&
        half == 0U && !bus.interrupts().pending();
}
