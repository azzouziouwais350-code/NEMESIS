#include <nemesis/mips/psx_bus.hpp>

#include <array>
#include <cstdint>
#include <cstdio>

auto test_sio1() -> bool {
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::PsxBus;
    constexpr std::uint32_t data = 0x1F801050U;
    constexpr std::uint32_t status = 0x1F801054U;
    constexpr std::uint32_t mode = 0x1F801058U;
    constexpr std::uint32_t control = 0x1F80105AU;
    constexpr std::uint32_t baud = 0x1F80105EU;
    constexpr std::uint32_t istat = 0x1F801070U;

    const auto fail = [](int stage) noexcept -> bool {
        std::fprintf(stderr, "[SIO1 diagnostic] stage %d failed\\n", stage);
        return fail(1);
    };
    PsxBus bus{};
    std::uint8_t byte = 0U;
    std::uint32_t status_value = 0U;
    std::uint16_t half = 0U;

    if (bus.read8(data, byte) != MemoryAccess::unmapped ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        status_value != 0U ||
        bus.write16(control, 0x0040U) != MemoryAccess::success ||
        bus.write16(mode, 0x004EU) != MemoryAccess::success ||
        bus.write16(baud, 18U) != MemoryAccess::success ||
        bus.write16(control, 0x0827U) != MemoryAccess::success)
        return fail(2);

    if (bus.read16(mode, half) != MemoryAccess::success || half != 0x004EU ||
        bus.read16(baud, half) != MemoryAccess::success || half != 18U)
        return fail(3);

    // CTS gates transmission. A byte written before CTS is asserted is held
    // and delivered once the external line becomes ready.
    if (bus.write8(data, 0xA5U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0005U) != 0U)
        return fail(4);
    bus.sio1().set_cts(true, bus.interrupts());
    std::uint8_t transmitted = 0U;
    // The start bit completes after one baud period; the full frame is
    // delivered only after the remaining data/parity/stop-bit time elapses.
    if (bus.sio1().pop_transmitted(transmitted) ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0105U) != 0x0100U)
        return fail(5);
    bus.advance_cpu_cycles(288U);
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0105U) != 0x0101U ||
        bus.sio1().pop_transmitted(transmitted))
        return fail(6);
    bus.advance_cpu_cycles(2880U);
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0xA5U ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0105U) != 0x0105U)
        return fail(7);

    // RX interrupt at one byte, with IRQ8 routed into I_STAT.
    bus.sio1().receive_byte(0x31U, bus.interrupts());
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0202U) != 0x0202U ||
        bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) == 0U)
        return fail(8);
    if (bus.read8(data, byte) != MemoryAccess::success || byte != 0x31U ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 1U)) != 0U)
        return fail(9);

    // Acknowledge the system latch first, then the SIO1 sticky IRQ.
    if (bus.write16(istat, static_cast<std::uint16_t>(~(1U << 8U))) !=
            MemoryAccess::success ||
        bus.write16(control, 0x0837U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 9U)) != 0U ||
        bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) != 0U)
        return fail(10);

    // RX threshold field 2 requests IRQ after four queued bytes, not one.
    if (bus.write16(control, 0x0A27U) != MemoryAccess::success)
        return fail(11);
    for (std::uint8_t i = 0U; i < 3U; ++i)
        bus.sio1().receive_byte(static_cast<std::uint8_t>(0x50U + i), bus.interrupts());
    if (bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) != 0U)
        return fail(12);
    bus.sio1().receive_byte(0x53U, bus.interrupts());
    if (bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) == 0U)
        return fail(13);
    if (bus.write16(istat, static_cast<std::uint16_t>(~(1U << 8U))) !=
            MemoryAccess::success ||
        bus.write16(control, 0x0A37U) != MemoryAccess::success)
        return fail(14);
    for (std::uint8_t i = 0U; i < 4U; ++i) {
        if (bus.read8(data, byte) != MemoryAccess::success ||
            byte != static_cast<std::uint8_t>(0x50U + i))
            return fail(15);
    }

    // Parity/framing flags are sticky until ERRRST; the RX FIFO holds eight
    // bytes and reports overrun rather than overwriting unread data.
    bus.sio1().receive_byte(0x11U, bus.interrupts(), true, true);
    for (std::uint8_t i = 0U; i < 7U; ++i)
        bus.sio1().receive_byte(static_cast<std::uint8_t>(0x20U + i), bus.interrupts());
    bus.sio1().receive_byte(0xFEU, bus.interrupts());
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0038U) != 0x0038U)
        return fail(16);

    constexpr std::array<std::uint8_t, 8U> expected{
        0x11U, 0x20U, 0x21U, 0x22U, 0x23U, 0x24U, 0x25U, 0x26U};
    for (const auto value : expected) {
        if (bus.read8(data, byte) != MemoryAccess::success || byte != value)
            return fail(17);
    }
    if (bus.read8(data, byte) != MemoryAccess::unmapped ||
        bus.write16(control, 0x0837U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0038U) != 0U)
        return fail(18);

    // Disabling RX clears the FIFO; reset clears mode, baud and line/error state.
    bus.sio1().receive_byte(0x77U, bus.interrupts());
    if (bus.write16(control, 0x0803U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 1U)) != 0U)
        return fail(19);
    if (bus.write16(control, 0x0040U) != MemoryAccess::success ||
        bus.read16(mode, half) != MemoryAccess::success || half != 0U ||
        bus.read16(baud, half) != MemoryAccess::success || half != 0U ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        status_value != 0U)
        return fail(20);

    // SIO1's register widths are enforced by the bus.
    if (bus.read16(status, half) != MemoryAccess::unmapped ||
        bus.write8(mode, 0U) != MemoryAccess::unmapped ||
        bus.write32(control, 0U) != MemoryAccess::unmapped)
        return fail(21);
    return true;
}
