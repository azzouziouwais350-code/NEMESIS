#include <nemesis/mips/cdrom_controller.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <cstdint>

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

    if (bus.write8(base + 4U, 0U) != MemoryAccess::unmapped ||
        bus.read8(base + 4U, value) != MemoryAccess::unmapped)
        return false;
    bus.reset_devices();
    return bus.read8(base + 2U, value) == MemoryAccess::success && value == 0U;
}
