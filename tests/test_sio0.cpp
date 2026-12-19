#include <nemesis/mips/psx_bus.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>

namespace {
auto sio0_test_failure(int line) noexcept -> bool {
    std::cerr << "[SIO0-TEST] failure at line " << line << "\n";
    return false;
}
} // namespace
auto test_sio0() -> bool {
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::PsxBus;
    constexpr std::uint32_t data = 0x1F801040U;
    constexpr std::uint32_t status = 0x1F801044U;
    constexpr std::uint32_t mode = 0x1F801048U;
    constexpr std::uint32_t control = 0x1F80104AU;
    constexpr std::uint32_t baud = 0x1F80104EU;
    constexpr std::uint32_t istat = 0x1F801070U;

    PsxBus bus{};
    if (bus.write16(mode, 0x000DU) != MemoryAccess::success ||
        bus.write16(baud, 0x0088U) != MemoryAccess::success ||
        bus.sio0().set_pressed_buttons(0U, (1U << 4U) | (1U << 14U)) == false ||
        bus.sio0().port(0U) == nullptr ||
        bus.write16(control, 0x1003U) != MemoryAccess::success)
        return sio0_test_failure(__LINE__);

    const auto transfer = [&bus](std::uint8_t sent, std::uint8_t& received) noexcept {
        if (bus.write8(data, sent) != MemoryAccess::success) return sio0_test_failure(__LINE__);
        bus.advance_cpu_cycles(2000U);
        return bus.read8(data, received) == MemoryAccess::success;
    };

    const auto reselect_pad = [&bus, &transfer]() noexcept {
        if (bus.write16(control, 0x1001U) != MemoryAccess::success ||
            bus.write16(control, 0x1003U) != MemoryAccess::success)
            return sio0_test_failure(__LINE__);
        std::uint8_t select_response = 0U;
        return transfer(0x01U, select_response) && select_response == 0xFFU;
    };

    std::uint8_t received = 0U;
    if (!transfer(0x01U, received) || received != 0xFFU ||
        !transfer(0x42U, received) || received != 0x41U ||
        !transfer(0x00U, received) || received != 0x5AU ||
        !transfer(0x00U, received) || received != 0xEFU ||
        !transfer(0x00U, received) || received != 0xBFU) {
        std::cerr << "[SIO0-TEST] digital pad poll sequence failed, last="
            << static_cast<unsigned>(received) << "\n";
        return sio0_test_failure(__LINE__);
    }

    std::uint32_t status_value = 0U;
    std::uint16_t interrupt_status = 0U;
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 1U)) != 0U ||
        (status_value & (1U << 2U)) == 0U ||
        (status_value & (1U << 9U)) == 0U ||
        bus.read16(istat, interrupt_status) != MemoryAccess::success ||
        (interrupt_status & (1U << 7U)) == 0U) {
        std::cerr << "[SIO0-TEST] FIFO/status/IRQ7 state failed status="
            << status_value << " I_STAT=" << interrupt_status << "\n";
        return sio0_test_failure(__LINE__);
    }

    // CTRL.4 acknowledges SIO's sticky IRQ and the system IRQ7 latch.
    if (bus.write16(control, 0x1013U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 9U)) != 0U ||
        bus.read16(istat, interrupt_status) != MemoryAccess::success ||
        (interrupt_status & (1U << 7U)) != 0U)
        return sio0_test_failure(__LINE__);

    // Configure the DualShock-compatible pad for analog mode.
    auto* first_port = bus.sio0().port(0U);
    if (first_port == nullptr) return sio0_test_failure(__LINE__);
    first_port->pad().set_analog_axes(0x12U, 0x34U, 0x56U, 0x78U);

    if (!reselect_pad() ||
        !transfer(0x43U, received) || received != 0x41U ||
        !transfer(0x00U, received) || received != 0x5AU ||
        !transfer(0x01U, received) || received != 0xEFU ||
        !transfer(0x00U, received) || received != 0xBFU ||
        !reselect_pad() ||
        !transfer(0x44U, received) || received != 0xF3U ||
        !transfer(0x00U, received) || received != 0x5AU ||
        !transfer(0x01U, received) || received != 0x00U ||
        !transfer(0x03U, received) || received != 0x00U) {
        std::cerr << "[SIO0-TEST] DualShock 43h/44h config entry failed, byte="
            << static_cast<unsigned>(received) << "\\n";
        return sio0_test_failure(__LINE__);
    }
    for (std::size_t i = 0U; i < 4U; ++i) {
        if (!transfer(0x00U, received) || received != 0x00U) return sio0_test_failure(__LINE__);
    }

    if (!reselect_pad() ||
        !transfer(0x45U, received) || received != 0xF3U ||
        !transfer(0x00U, received) || received != 0x5AU ||
        !transfer(0x00U, received) || received != 0x03U ||
        !transfer(0x00U, received) || received != 0x02U ||
        !transfer(0x00U, received) || received != 0x01U ||
        !transfer(0x00U, received) || received != 0x02U ||
        !transfer(0x00U, received) || received != 0x01U ||
        !transfer(0x00U, received) || received != 0x00U)
        return sio0_test_failure(__LINE__);

    if (!reselect_pad() ||
        !transfer(0x43U, received) || received != 0xF3U ||
        !transfer(0x00U, received) || received != 0x5AU ||
        !transfer(0x00U, received) || received != 0x00U) {
        std::cerr << "[SIO0-TEST] DualShock configuration exit failed, byte="
            << static_cast<unsigned>(received) << "\\n";
        return sio0_test_failure(__LINE__);
    }
    for (std::size_t i = 0U; i < 5U; ++i) {
        if (!transfer(0x00U, received) || received != 0x00U) return sio0_test_failure(__LINE__);
    }

    if (!reselect_pad() ||
        !transfer(0x42U, received) || received != 0x73U ||
        !transfer(0x00U, received) || received != 0x5AU ||
        !transfer(0x00U, received) || received != 0xEFU ||
        !transfer(0x00U, received) || received != 0xBFU ||
        !transfer(0x00U, received) || received != 0x12U ||
        !transfer(0x00U, received) || received != 0x34U ||
        !transfer(0x00U, received) || received != 0x56U ||
        !transfer(0x00U, received) || received != 0x78U ||
        !first_port->pad().analog_mode() ||
        first_port->pad().configuration_mode())
        return sio0_test_failure(__LINE__);

    // Release /CS and select the memory-card device on the same physical port.
    if (bus.write16(control, 0x1001U) != MemoryAccess::success ||
        bus.write16(control, 0x1003U) != MemoryAccess::success)
        return sio0_test_failure(__LINE__);

    if (!transfer(0x81U, received) || received != 0xFFU ||
        !transfer(0x52U, received) || received != 0x08U ||
        !transfer(0x00U, received) || received != 0x5AU ||
        !transfer(0x00U, received) || received != 0x5DU ||
        !transfer(0x00U, received) || received != 0x00U ||
        !transfer(0x00U, received) || received != 0x00U ||
        !transfer(0x00U, received) || received != 0x5CU ||
        !transfer(0x00U, received) || received != 0x5DU ||
        !transfer(0x00U, received) || received != 0x00U ||
        !transfer(0x00U, received) || received != 0x00U) {
        std::cerr << "[SIO0-TEST] memory-card read header failed, last="
            << static_cast<unsigned>(received) << "\n";
        return sio0_test_failure(__LINE__);
    }

    std::array<std::uint8_t, 128U> sector_zero{};
    std::uint8_t expected_checksum = 0U;
    for (auto& byte : sector_zero) {
        if (!transfer(0x00U, received)) return sio0_test_failure(__LINE__);
        byte = received;
        if (&byte != &sector_zero.back()) expected_checksum ^= byte;
    }
    // The XOR includes the two address bytes and all 128 data bytes.
    expected_checksum ^= sector_zero.back();
    if (sector_zero[0] != 0x4DU || sector_zero[1] != 0x43U ||
        !transfer(0x00U, received) || received != expected_checksum ||
        !transfer(0x00U, received) || received != 0x47U) {
        std::cerr << "[SIO0-TEST] memory-card sector 0 data/checksum failed checksum="
            << static_cast<unsigned>(received) << "\n";
        return sio0_test_failure(__LINE__);
    }

    if (bus.write16(control, 0x1001U) != MemoryAccess::success ||
        bus.write16(control, 0x1003U) != MemoryAccess::success)
        return sio0_test_failure(__LINE__);

    // Write a complete 128-byte sector, including the address in the checksum.
    if (!transfer(0x81U, received) || received != 0xFFU ||
        !transfer(0x57U, received) || received != 0x08U ||
        !transfer(0x00U, received) || received != 0x5AU ||
        !transfer(0x00U, received) || received != 0x5DU ||
        !transfer(0x00U, received) || received != 0x00U ||
        !transfer(0x01U, received) || received != 0x00U)
        return sio0_test_failure(__LINE__);
    std::array<std::uint8_t, 128U> written{};
    std::uint8_t write_checksum = 0x01U;
    for (std::size_t i = 0U; i < written.size(); ++i) {
        written[i] = static_cast<std::uint8_t>(i ^ 0xA5U);
        write_checksum ^= written[i];
        if (!transfer(written[i], received)) return sio0_test_failure(__LINE__);
    }
    if (!transfer(write_checksum, received) ||
        !transfer(0x00U, received) || received != 0x5CU ||
        !transfer(0x00U, received) || received != 0x5DU ||
        !transfer(0x00U, received) || received != 0x47U)
        return sio0_test_failure(__LINE__);

    std::array<std::uint8_t, 128U> readback{};
    auto* card = bus.sio0().memory_card(0U);
    if (card == nullptr || !card->read_sector(1U, readback) ||
        readback != written)
        return sio0_test_failure(__LINE__);

    // Invalid card reads still return both confirmation address bytes,
    // with FFh in the invalid low-address confirmation before terminating.
    if (bus.write16(control, 0x1001U) != MemoryAccess::success ||
        bus.write16(control, 0x1003U) != MemoryAccess::success)
        return sio0_test_failure(__LINE__);
    constexpr std::array<std::uint8_t, 10U> invalid_read_tx{
        0x81U, 0x52U, 0x00U, 0x00U, 0x04U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
    constexpr std::array<std::uint8_t, 10U> invalid_read_rx{
        0xFFU, 0x00U, 0x5AU, 0x5DU, 0x00U,
        0x04U, 0x5CU, 0x5DU, 0xFFU, 0xFFU};
    for (std::size_t i = 0U; i < invalid_read_tx.size(); ++i) {
        if (!transfer(invalid_read_tx[i], received) || received != invalid_read_rx[i]) {
            std::cerr << "[SIO0-TEST] invalid memory-card read byte " << i
                << " expected " << static_cast<unsigned>(invalid_read_rx[i])
                << " got " << static_cast<unsigned>(received) << "\\n";
            return sio0_test_failure(__LINE__);
        }
    }

    // Port-select bit 13 routes the next controller transaction to port 2.
    if (bus.write16(control, 0x3001U) != MemoryAccess::success ||
        bus.write16(control, 0x3003U) != MemoryAccess::success ||
        bus.sio0().set_pressed_buttons(1U, 1U << 15U) == false ||
        !transfer(0x01U, received) || received != 0xFFU ||
        !transfer(0x42U, received) || received != 0x41U ||
        !transfer(0x00U, received) || received != 0x5AU ||
        !transfer(0x00U, received) || received != 0xFFU ||
        !transfer(0x00U, received) || received != 0x7FU)
        return sio0_test_failure(__LINE__);

    bus.reset_devices();
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        status_value != 0x00000005U)
        return sio0_test_failure(__LINE__);

    // SIO0 wide reads expose FIFO previews: a 16-bit read consumes one
    // entry, while a 32-bit read consumes up to four entries.
    if (bus.write16(mode, 0x0000U) != MemoryAccess::success ||
        bus.write16(baud, 0x0088U) != MemoryAccess::success ||
        bus.write16(control, 0x1003U) != MemoryAccess::success ||
        bus.write8(data, 0x01U) != MemoryAccess::success)
        return sio0_test_failure(__LINE__);
    bus.advance_cpu_cycles(1088U);
    if (bus.write8(data, 0x42U) != MemoryAccess::success)
        return sio0_test_failure(__LINE__);
    bus.advance_cpu_cycles(1088U);
    std::uint16_t sio0_preview16 = 0U;
    if (bus.read16(data, sio0_preview16) != MemoryAccess::success ||
        sio0_preview16 != 0x73FFU ||
        bus.read8(data, received) != MemoryAccess::success ||
        received != 0x73U ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 1U)) != 0U)
        return sio0_test_failure(__LINE__);

    bus.reset_devices();
    if (bus.write16(mode, 0x0000U) != MemoryAccess::success ||
        bus.write16(baud, 0x0088U) != MemoryAccess::success ||
        bus.write16(control, 0x1003U) != MemoryAccess::success)
        return sio0_test_failure(__LINE__);
    constexpr std::array<std::uint8_t, 4U> wide_read_tx{0x01U, 0x42U, 0x00U, 0x00U};
    for (const auto byte : wide_read_tx) {
        if (bus.write8(data, byte) != MemoryAccess::success)
            return sio0_test_failure(__LINE__);
        bus.advance_cpu_cycles(1088U);
    }
    std::uint32_t sio0_preview32 = 0U;
    if (bus.read32(data, sio0_preview32) != MemoryAccess::success ||
        sio0_preview32 != 0xEF5A73FFU ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 1U)) != 0U)
        return sio0_test_failure(__LINE__);

    bus.reset_devices();
    // DSR is a 100-cycle pulse. It must expire inside a large advance call
    // when the transfer completes before that call's end.
    if (bus.write16(mode, 0x0000U) != MemoryAccess::success ||
        bus.write16(baud, 0x0088U) != MemoryAccess::success ||
        bus.write16(control, 0x1003U) != MemoryAccess::success ||
        bus.write8(data, 0x01U) != MemoryAccess::success)
        return sio0_test_failure(__LINE__);
    // 8 synchronous data bits at 0x88 reload: 8 * 136 CPU cycles.
    bus.advance_cpu_cycles(1088U);
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 7U)) == 0U) {
        std::cerr << "[SIO0-TEST] DSR not active at transfer completion: " << status_value << "\\n";
        return sio0_test_failure(__LINE__);
    }
    // IRQ7 is edge-latched in I_STAT, while the SIO0 ACK source remains
    // active for the rest of the 100-cycle DSR pulse. Acknowledge the system
    // latch first, then SIO_CTRL; the still-active source must reassert IRQ7.
    const auto clear_istat_access = bus.write32(istat, ~(1U << 7U));
    const auto ack_control_access = bus.write16(control, 0x1013U);
    const auto ack_status_access = bus.read32(status, status_value);
    const auto ack_istat_access = bus.read16(istat, interrupt_status);
    if (clear_istat_access != MemoryAccess::success ||
        ack_control_access != MemoryAccess::success ||
        ack_status_access != MemoryAccess::success ||
        (status_value & (1U << 9U)) == 0U ||
        ack_istat_access != MemoryAccess::success ||
        (interrupt_status & (1U << 7U)) == 0U) {
        std::cerr << "[SIO0-TEST] ACK irq clear=" << static_cast<unsigned>(clear_istat_access)
            << " control=" << static_cast<unsigned>(ack_control_access)
            << " status_access=" << static_cast<unsigned>(ack_status_access)
            << " status=0x" << std::hex << status_value
            << " istat_access=" << static_cast<unsigned>(ack_istat_access)
            << " istat=0x" << interrupt_status << std::dec << "\\n";
        return sio0_test_failure(__LINE__);
    }

    bus.advance_cpu_cycles(99U);
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 7U)) == 0U) {
        std::cerr << "[SIO0-TEST] DSR expired before 100 cycles: " << status_value << "\\n";
        return sio0_test_failure(__LINE__);
    }
    bus.advance_cpu_cycles(1U);
    if (bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 7U)) != 0U) {
        std::cerr << "[SIO0-TEST] DSR remained active after 100 cycles: " << status_value << "\\n";
        return sio0_test_failure(__LINE__);
    }
    // Once DSR is inactive, the same acknowledgement sequence must stay
    // cleared rather than spuriously reasserting IRQ7.
    if (bus.write32(istat, ~(1U << 7U)) != MemoryAccess::success ||
        bus.write16(control, 0x1013U) != MemoryAccess::success ||
        bus.read32(status, status_value) != MemoryAccess::success ||
        (status_value & (1U << 9U)) != 0U ||
        bus.read16(istat, interrupt_status) != MemoryAccess::success ||
        (interrupt_status & (1U << 7U)) != 0U)
        return sio0_test_failure(__LINE__);

    std::uint8_t dsr_received = 0U;
    if (bus.read8(data, dsr_received) != MemoryAccess::success ||
        dsr_received != 0xFFU)
        return sio0_test_failure(__LINE__);

    // Arm the multitap with TAP=01, then read the next transaction's
    // 5A80 header and four fixed eight-byte controller slots.
    auto* multitap_port = bus.sio0().port(0U);
    if (multitap_port == nullptr ||
        !multitap_port->set_multitap_slot_present(1U, true))
        return sio0_test_failure(__LINE__);
    auto* second_pad = multitap_port->multitap_pad(1U);
    if (second_pad == nullptr) return sio0_test_failure(__LINE__);
    multitap_port->pad().set_pressed_buttons(1U << 4U);
    second_pad->set_pressed_buttons(1U << 5U);

    const auto pad_zero_id = multitap_port->pad().analog_mode() ? 0x73U : 0x41U;
    const auto pad_zero_payload_bytes =
        multitap_port->pad().analog_mode() ? 7U : 3U;
    if (bus.write16(control, 0x1001U) != MemoryAccess::success ||
        bus.write16(control, 0x1003U) != MemoryAccess::success ||
        !transfer(0x01U, received) || received != 0xFFU ||
        !transfer(0x42U, received) || received != pad_zero_id ||
        !transfer(0x01U, received) || received != 0x5AU) {
        std::cerr << "[SIO0-TEST] multitap arming header failed, last="
            << static_cast<unsigned>(received) << "\\n";
        return sio0_test_failure(__LINE__);
    }
    for (std::size_t i = 1U; i < pad_zero_payload_bytes; ++i) {
        if (!transfer(0x00U, received)) {
            std::cerr << "[SIO0-TEST] multitap arming payload failed at " << i << "\\n";
            return sio0_test_failure(__LINE__);
        }
    }
    if (!multitap_port->multitap_armed()) {
        std::cerr << "[SIO0-TEST] TAP=01 did not arm multitap\\n";
        return sio0_test_failure(__LINE__);
    }
    if (!reselect_pad() ||
        !transfer(0x42U, received) || received != 0x80U ||
        !transfer(0x00U, received) || received != 0x5AU) {
        std::cerr << "[SIO0-TEST] multitap header failed, last=" << static_cast<unsigned>(received) << "\\n";
        return sio0_test_failure(__LINE__);
    }

    constexpr std::array<std::uint8_t, 32U> expected_multitap_slots{
        0x73U, 0x5AU, 0xEFU, 0xFFU, 0x12U, 0x34U, 0x56U, 0x78U,
        0x41U, 0x5AU, 0xDFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
        0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
        0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU};
    for (std::size_t i = 0U; i < expected_multitap_slots.size(); ++i) {
        if (!transfer(0x00U, received) || received != expected_multitap_slots[i]) {
            std::cerr << "[SIO0-TEST] multitap payload byte " << i << " expected "
                << static_cast<unsigned>(expected_multitap_slots[i]) << " got "
                << static_cast<unsigned>(received) << "\\n";
            return sio0_test_failure(__LINE__);
        }
    }

    // Method 2 addresses slot B directly; absent slot C must remain idle.
    if (bus.write16(control, 0x1001U) != MemoryAccess::success ||
        bus.write16(control, 0x1003U) != MemoryAccess::success ||
        !transfer(0x02U, received) || received != 0xFFU ||
        !transfer(0x42U, received) || received != 0x41U ||
        !transfer(0x00U, received) || received != 0x5AU ||
        !transfer(0x00U, received) || received != 0xDFU ||
        !transfer(0x00U, received) || received != 0xFFU)
        return sio0_test_failure(__LINE__);

    if (bus.write16(control, 0x1001U) != MemoryAccess::success ||
        bus.write16(control, 0x1003U) != MemoryAccess::success ||
        !transfer(0x03U, received) || received != 0xFFU ||
        !transfer(0x42U, received) || received != 0xFFU)
        return sio0_test_failure(__LINE__);

    // Multitap memory cards use addresses 81h..84h independently of pads.
    if (!multitap_port->set_multitap_card_slot_present(1U, true))
        return sio0_test_failure(__LINE__);
    auto* second_card = multitap_port->memory_card_slot(1U);
    if (second_card == nullptr) return sio0_test_failure(__LINE__);
    std::array<std::uint8_t, 128U> second_card_sector{};
    second_card_sector.fill(0xC3U);
    if (!second_card->write_sector(7U, second_card_sector))
        return sio0_test_failure(__LINE__);

    if (bus.write16(control, 0x1001U) != MemoryAccess::success ||
        bus.write16(control, 0x1003U) != MemoryAccess::success ||
        !transfer(0x82U, received) || received != 0xFFU ||
        !transfer(0x52U, received) || received != 0x08U ||
        !transfer(0x00U, received) || received != 0x5AU ||
        !transfer(0x00U, received) || received != 0x5DU ||
        !transfer(0x00U, received) || received != 0x00U ||
        !transfer(0x07U, received) || received != 0x00U ||
        !transfer(0x00U, received) || received != 0x5CU ||
        !transfer(0x00U, received) || received != 0x5DU ||
        !transfer(0x00U, received) || received != 0x00U ||
        !transfer(0x00U, received) || received != 0x07U)
        return sio0_test_failure(__LINE__);
    std::uint8_t second_card_checksum = 0x07U;
    for (std::size_t i = 0U; i < second_card_sector.size(); ++i) {
        if (!transfer(0x00U, received) || received != 0xC3U)
            return sio0_test_failure(__LINE__);
        second_card_checksum ^= received;
    }
    if (!transfer(0x00U, received) || received != second_card_checksum ||
        !transfer(0x00U, received) || received != 0x47U)
        return sio0_test_failure(__LINE__);

    // Slot C has no inserted card by default and must not acknowledge 83h.
    if (bus.write16(control, 0x1001U) != MemoryAccess::success ||
        bus.write16(control, 0x1003U) != MemoryAccess::success ||
        !transfer(0x83U, received) || received != 0xFFU ||
        !transfer(0x52U, received) || received != 0xFFU)
        return sio0_test_failure(__LINE__);

    return true;
}