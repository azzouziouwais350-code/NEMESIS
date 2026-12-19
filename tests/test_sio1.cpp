#include <nemesis/mips/psx_bus.hpp>

#include <array>
#include <cstdint>
#include <cstdio>

auto test_sio1() -> bool {
    const auto fail = [](int line) noexcept -> bool {
        std::fprintf(stderr, "SIO1 test failed at line %d\\n", line);
        return false;
    };
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::PsxBus;
    constexpr std::uint32_t data = 0x1F801050U;
    constexpr std::uint32_t status = 0x1F801054U;
    constexpr std::uint32_t mode = 0x1F801058U;
    constexpr std::uint32_t control = 0x1F80105AU;
    constexpr std::uint32_t baud = 0x1F80105EU;
    constexpr std::uint32_t istat = 0x1F801070U;

    PsxBus bus{};
    std::uint8_t byte = 0U;
    std::uint32_t status_value = 0U;
    std::uint16_t half = 0U;
    std::uint8_t transmitted = 0U;

    if (bus.read8(data, byte) != MemoryAccess::unmapped ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        status_value != 0U ||
        bus.write16(control, 0x0040U) != MemoryAccess::success ||
        bus.write16(mode, 0x0000U) != MemoryAccess::success ||
        bus.write16(baud, 18U) != MemoryAccess::success ||
        bus.write16(control, 0x0827U) != MemoryAccess::success)
        return fail(__LINE__);

    // SIO1 mode 00 stops its baud clock. A queued byte must remain pending
    // until a nonzero baud factor is selected.
    if (bus.write8(data, 0xA4U) != MemoryAccess::success)
        return fail(__LINE__);
    bus.sio1().set_cts(true, bus.interrupts());
    bus.advance_cpu_cycles(5000U);
    if (bus.sio1().pop_transmitted(transmitted) ||
        bus.write16(mode, 0x004EU) != MemoryAccess::success)
        return fail(__LINE__);
    bus.advance_cpu_cycles(2880U);
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0xA4U)
        return fail(__LINE__);
    bus.sio1().set_cts(false, bus.interrupts());

    // TX-ready IRQ must wait until both TXEN and CTS permit transmission.
    if (bus.write16(control, 0x0C27U) != MemoryAccess::success ||
        bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) != 0U)
        return fail(__LINE__);
    bus.sio1().set_cts(true, bus.interrupts());
    if (bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) == 0U ||
        bus.write16(istat, static_cast<std::uint16_t>(~(1U << 8U))) !=
            MemoryAccess::success ||
        bus.write16(control, 0x0827U) != MemoryAccess::success ||
        bus.write16(control, 0x0837U) != MemoryAccess::success)
        return fail(__LINE__);
    bus.sio1().set_cts(false, bus.interrupts());

    if (bus.read16(mode, half) != MemoryAccess::success || half != 0x004EU ||
        bus.read16(baud, half) != MemoryAccess::success || half != 18U)
        return fail(__LINE__);

    // CTS gates transmission. A byte written before CTS is asserted is held
    // and delivered once the external line becomes ready.
    if (bus.write8(data, 0xA5U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0005U) != 0U)
        return fail(__LINE__);
    bus.sio1().set_cts(true, bus.interrupts());
    // The start bit completes after one baud period; the full frame is
    // delivered only after the remaining data/parity/stop-bit time elapses.
    if (bus.sio1().pop_transmitted(transmitted) ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0105U) != 0x0100U)
        return fail(__LINE__);
    bus.advance_cpu_cycles(288U);
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0105U) != 0x0101U ||
        bus.sio1().pop_transmitted(transmitted))
        return fail(__LINE__);
    bus.advance_cpu_cycles(2592U);
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0xA5U ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0105U) != 0x0105U)
        return fail(__LINE__);

    // The 1.5-stop-bit mode must retain the half-bit timing component.
    if (bus.write16(mode, 0x008EU) != MemoryAccess::success ||
        bus.write8(data, 0xB6U) != MemoryAccess::success)
        return fail(__LINE__);
    bus.advance_cpu_cycles(3023U);
    if (bus.sio1().pop_transmitted(transmitted))
        return fail(__LINE__);
    bus.advance_cpu_cycles(1U);
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0xB6U ||
        bus.write16(mode, 0x004EU) != MemoryAccess::success)
        return fail(__LINE__);

    // Once the first start bit has left, one subsequent byte can be held.
    if (bus.write8(data, 0x5AU) != MemoryAccess::success)
        return fail(__LINE__);
    bus.advance_cpu_cycles(288U);
    if (bus.write8(data, 0xC3U) != MemoryAccess::success)
        return fail(__LINE__);
    bus.advance_cpu_cycles(2592U);
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0x5AU)
        return fail(__LINE__);
    bus.advance_cpu_cycles(2880U);
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0xC3U ||
        bus.sio1().pop_transmitted(transmitted))
        return fail(__LINE__);

    // Before the start bit is sent, a new DR write replaces the byte being staged.
    if (bus.write8(data, 0x40U) != MemoryAccess::success ||
        bus.write8(data, 0x41U) != MemoryAccess::success)
        return fail(__LINE__);
    bus.advance_cpu_cycles(2880U);
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0x41U ||
        bus.sio1().pop_transmitted(transmitted))
        return fail(__LINE__);

    // After the start bit, SIO1 has one holding byte; repeated writes replace it.
    if (bus.write8(data, 0x50U) != MemoryAccess::success)
        return fail(__LINE__);
    bus.advance_cpu_cycles(288U);
    if (bus.write8(data, 0x60U) != MemoryAccess::success ||
        bus.write8(data, 0x61U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 4U)) != 0U)
        return fail(__LINE__);
    bus.advance_cpu_cycles(2592U);
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0x50U)
        return fail(__LINE__);
    bus.advance_cpu_cycles(2880U);
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0x61U ||
        bus.sio1().pop_transmitted(transmitted))
        return fail(__LINE__);

    // TXEN is latched at the DR write: a byte waiting for CTS still starts
    // even if TXEN is cleared before CTS becomes available.
    bus.sio1().set_cts(false, bus.interrupts());
    if (bus.write8(data, 0x70U) != MemoryAccess::success ||
        bus.write16(control, 0x0826U) != MemoryAccess::success)
        return fail(__LINE__);
    bus.sio1().set_cts(true, bus.interrupts());
    bus.advance_cpu_cycles(2880U);
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0x70U ||
        bus.write16(control, 0x0827U) != MemoryAccess::success)
        return fail(__LINE__);

    // A byte written with TXEN clear waits until TXEN is enabled.
    if (bus.write16(control, 0x0826U) != MemoryAccess::success ||
        bus.write8(data, 0x72U) != MemoryAccess::success ||
        bus.sio1().pop_transmitted(transmitted) ||
        bus.write16(control, 0x0827U) != MemoryAccess::success)
        return fail(__LINE__);
    bus.advance_cpu_cycles(2880U);
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0x72U)
        return fail(__LINE__);

    // A full host-output queue must apply backpressure without losing the
    // next pending byte. Draining one slot and advancing the bus resumes TX.
    for (std::uint32_t i = 0U; i < nemesis::mips::Sio1Controller::tx_queue_capacity; ++i) {
        if (bus.write8(data, static_cast<std::uint8_t>(i)) != MemoryAccess::success)
            return fail(__LINE__);
        bus.advance_cpu_cycles(2880U);
    }
    if (bus.write8(data, 0xE7U) != MemoryAccess::success)
        return fail(__LINE__);
    bus.advance_cpu_cycles(2880U);
    if (bus.sio1().pop_transmitted(transmitted) == false || transmitted != 0U)
        return fail(__LINE__);
    bus.advance_cpu_cycles(2880U);
    for (std::uint32_t i = 1U; i < nemesis::mips::Sio1Controller::tx_queue_capacity; ++i) {
        if (!bus.sio1().pop_transmitted(transmitted) ||
            transmitted != static_cast<std::uint8_t>(i))
            return fail(__LINE__);
    }
    if (!bus.sio1().pop_transmitted(transmitted) || transmitted != 0xE7U ||
        bus.sio1().pop_transmitted(transmitted))
        return fail(__LINE__);

    // RX interrupt at one byte, with IRQ8 routed into I_STAT.
    bus.sio1().receive_byte(0x31U, bus.interrupts());
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0202U) != 0x0202U ||
        bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) == 0U)
        return fail(__LINE__);
    if (bus.read8(data, byte) != MemoryAccess::success || byte != 0x31U ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 1U)) != 0U)
        return fail(__LINE__);

    // Acknowledge the system latch first, then the SIO1 sticky IRQ.
    if (bus.write16(istat, static_cast<std::uint16_t>(~(1U << 8U))) !=
            MemoryAccess::success ||
        bus.write16(control, 0x0837U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 9U)) != 0U ||
        bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) != 0U)
        return fail(__LINE__);

    // RX threshold field 2 requests IRQ after four queued bytes, not one.
    if (bus.write16(control, 0x0A27U) != MemoryAccess::success)
        return fail(__LINE__);
    for (std::uint8_t i = 0U; i < 3U; ++i)
        bus.sio1().receive_byte(static_cast<std::uint8_t>(0x50U + i), bus.interrupts());
    if (bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) != 0U)
        return fail(__LINE__);
    bus.sio1().receive_byte(0x53U, bus.interrupts());
    if (bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) == 0U)
        return fail(__LINE__);
    if (bus.write16(istat, static_cast<std::uint16_t>(~(1U << 8U))) !=
            MemoryAccess::success ||
        bus.write16(control, 0x0A37U) != MemoryAccess::success)
        return fail(__LINE__);
    for (std::uint8_t i = 0U; i < 4U; ++i) {
        if (bus.read8(data, byte) != MemoryAccess::success ||
            byte != static_cast<std::uint8_t>(0x50U + i))
            return fail(__LINE__);
    }

    // Parity/framing flags are sticky until ERRRST. On RX overrun, SIO1
    // replaces the newest FIFO entry while preserving the older unread bytes.
    bus.sio1().receive_byte(0x11U, bus.interrupts(), true, true);
    for (std::uint8_t i = 0U; i < 7U; ++i)
        bus.sio1().receive_byte(static_cast<std::uint8_t>(0x20U + i), bus.interrupts());
    bus.sio1().receive_byte(0xFEU, bus.interrupts());
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0038U) != 0x0038U)
        return fail(__LINE__);

    constexpr std::array<std::uint8_t, 8U> expected{
        0x11U, 0x20U, 0x21U, 0x22U, 0x23U, 0x24U, 0x25U, 0xFEU};
    for (const auto value : expected) {
        if (bus.read8(data, byte) != MemoryAccess::success || byte != value)
            return fail(__LINE__);
    }
    if (bus.read8(data, byte) != MemoryAccess::unmapped ||
        bus.write16(istat, static_cast<std::uint16_t>(~(1U << 8U))) !=
            MemoryAccess::success ||
        bus.write16(control, 0x0837U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0038U) != 0U)
        return fail(__LINE__);

    // DSR is a level input and can independently request the SIO1 IRQ.
    if (bus.write16(control, 0x1837U) != MemoryAccess::success ||
        bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) != 0U)
        return fail(__LINE__);
    bus.sio1().set_dsr(true, bus.interrupts());
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0280U) != 0x0280U ||
        bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) == 0U)
        return fail(__LINE__);
    // Acknowledge I_STAT before ERRRST, then disable DSR IRQ while DSR is high.
    if (bus.write16(istat, static_cast<std::uint16_t>(~(1U << 8U))) !=
            MemoryAccess::success ||
        bus.write16(control, 0x0837U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & 0x0280U) != 0x0080U ||
        bus.read16(istat, half) != MemoryAccess::success ||
        (half & (1U << 8U)) != 0U)
        return fail(__LINE__);
    bus.sio1().set_dsr(false, bus.interrupts());

    // Disabling RX clears the FIFO; reset clears mode, baud and line/error state.
    bus.sio1().receive_byte(0x77U, bus.interrupts());
    if (bus.write16(control, 0x0803U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 1U)) != 0U)
        return fail(__LINE__);
    if (bus.write16(control, 0x0040U) != MemoryAccess::success ||
        bus.read16(mode, half) != MemoryAccess::success || half != 0U ||
        bus.read16(baud, half) != MemoryAccess::success || half != 0U ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        status_value != 0U)
        return fail(__LINE__);

    // Documented SIO1 DTR, BRK and RTS bits survive control-register
    // writes; SIO0-only/reserved upper bits are masked off.
    PsxBus control_bus{};
    if (control_bus.write16(control, 0xE8AFU) != MemoryAccess::success ||
        control_bus.read16(control, half) != MemoryAccess::success ||
        half != 0x08AFU)
        return fail(__LINE__);

    // The 32-bit DR view previews four FIFO bytes but consumes only one.
    PsxBus preview_bus{};
    if (preview_bus.write16(control, 0x0004U) != MemoryAccess::success)
        return fail(__LINE__);
    for (std::uint8_t i = 0U; i < 5U; ++i)
        preview_bus.sio1().receive_byte(static_cast<std::uint8_t>(0x10U + i),
            preview_bus.interrupts());
    std::uint32_t preview = 0U;
    if (preview_bus.read32(data, preview) != MemoryAccess::success ||
        preview != 0x13121110U ||
        preview_bus.read8(data, byte) != MemoryAccess::success || byte != 0x11U ||
        preview_bus.read32(data, preview) != MemoryAccess::success ||
        preview != 0x141312U)
        return fail(__LINE__);

    // A 32-bit DR write transmits only its low byte, matching the data port.
    if (preview_bus.write16(mode, 0x004EU) != MemoryAccess::success ||
        preview_bus.write16(baud, 18U) != MemoryAccess::success ||
        preview_bus.write16(control, 0x0005U) != MemoryAccess::success)
        return fail(__LINE__);
    preview_bus.sio1().set_cts(true, preview_bus.interrupts());
    if (preview_bus.write32(data, 0xAABBCC5AU) != MemoryAccess::success)
        return fail(__LINE__);
    preview_bus.advance_cpu_cycles(2880U);
    if (!preview_bus.sio1().pop_transmitted(transmitted) || transmitted != 0x5AU)
        return fail(__LINE__);

    // SIO1's register widths are enforced by the bus.
    if (bus.read16(status, half) != MemoryAccess::unmapped ||
        bus.write8(mode, 0U) != MemoryAccess::unmapped ||
        bus.write32(control, 0U) != MemoryAccess::unmapped)
        return fail(__LINE__);
    return true;
}
