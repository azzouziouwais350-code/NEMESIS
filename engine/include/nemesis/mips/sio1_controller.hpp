#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <nemesis/mips/interrupt_controller.hpp>

namespace nemesis::mips {

// Register/FIFO model for the PS1 asynchronous serial port (SIO1).
// UART framing is advanced in CPU cycles; electrical line sampling and the
// external host transport remain the responsibility of the frontend.
class Sio1Controller final {
public:
    static constexpr std::uint32_t base_address = 0x1F801050U;
    static constexpr std::uint32_t data_offset = 0x00U;
    static constexpr std::uint32_t status_offset = 0x04U;
    static constexpr std::uint32_t mode_offset = 0x08U;
    static constexpr std::uint32_t control_offset = 0x0AU;
    static constexpr std::uint32_t misc_offset = 0x0CU;
    static constexpr std::uint32_t baud_offset = 0x0EU;
    static constexpr std::size_t fifo_capacity = 8U;
    static constexpr std::size_t tx_queue_capacity = 256U;
    static constexpr std::uint32_t irq_line = 1U << 8U;

    [[nodiscard]] auto status() const noexcept -> std::uint32_t {
        std::uint32_t value = 0U;
        if ((control_ & tx_enable) != 0U && cts_ &&
            !tx_pending_valid_ && (!tx_busy_ || tx_ready_))
            value |= 1U << 0U;
        if (rx_count_ != 0U) value |= 1U << 1U;
        if ((control_ & tx_enable) != 0U && cts_ &&
            !tx_busy_ && !tx_pending_valid_) value |= 1U << 2U;
        if (parity_error_) value |= 1U << 3U;
        if (overrun_error_) value |= 1U << 4U;
        if (framing_error_) value |= 1U << 5U;
        if (rx_input_level_) value |= 1U << 6U;
        if (dsr_) value |= 1U << 7U;
        if (cts_) value |= 1U << 8U;
        if (irq_latched_) value |= 1U << 9U;
        return value;
    }

    [[nodiscard]] auto read_data(std::uint8_t& value) noexcept -> bool {
        if (rx_count_ == 0U) return false;
        value = rx_fifo_[rx_head_];
        rx_head_ = (rx_head_ + 1U) % fifo_capacity;
        --rx_count_;
        return true;
    }

    // A 32-bit DR read returns up to four FIFO entries and consumes
    // up to four bytes, matching the hardware's wide-read FIFO behavior.
    [[nodiscard]] auto read_data32(std::uint32_t& value) noexcept -> bool {
        if (rx_count_ == 0U) return false;
        value = 0U;
        const auto preview_count = std::min<std::size_t>(rx_count_, 4U);
        for (std::size_t i = 0U; i < preview_count; ++i) {
            const auto index = (rx_head_ + i) % fifo_capacity;
            value |= static_cast<std::uint32_t>(rx_fifo_[index]) << (8U * i);
        }
        const auto consumed = std::min<std::size_t>(rx_count_, 4U);
        rx_head_ = (rx_head_ + consumed) % fifo_capacity;
        rx_count_ -= consumed;
        return true;
    }

    auto write_data(std::uint8_t value, InterruptController& interrupts) noexcept -> void {
        if (tx_busy_ && tx_start_remaining_ != 0U) {
            // Before the start bit has left the transmitter, another DR write
            // replaces the byte that is about to be shifted out.
            active_tx_data_ = value;
        } else {
            // SIO1 has one holding byte behind the shift register. Repeated
            // writes replace that byte; this is not an eight-byte TX FIFO.
            tx_pending_data_ = value;
            tx_pending_valid_ = true;
            tx_pending_enable_latched_ = (control_ & tx_enable) != 0U;
            if (tx_busy_) tx_ready_ = false;
        }
        service_tx();
        update_irq(interrupts);
    }

    [[nodiscard]] auto read16(std::uint32_t offset, std::uint16_t& value) const noexcept
        -> bool {
        switch (offset) {
        case mode_offset: value = mode_; return true;
        case control_offset: value = control_ & readable_control_mask; return true;
        case misc_offset: value = misc_; return true;
        case baud_offset: value = baud_; return true;
        default: return false;
        }
    }

    auto write16(std::uint32_t offset, std::uint16_t value,
        InterruptController& interrupts) noexcept -> bool {
        switch (offset) {
        case mode_offset:
            mode_ = value & 0x00FFU;
            service_tx();
            update_irq(interrupts);
            return true;
        case control_offset:
            if ((value & (1U << 6U)) != 0U) {
                reset();
                return true;
            }
            if ((value & (1U << 4U)) != 0U) {
                parity_error_ = false;
                overrun_error_ = false;
                framing_error_ = false;
                irq_latched_ = false;
            }
            control_ = value & writable_control_mask;
            if ((control_ & rx_enable) == 0U) {
                rx_head_ = 0U;
                rx_count_ = 0U;
            }
            service_tx();
            update_irq(interrupts);
            return true;
        case misc_offset:
            misc_ = value;
            return true;
        case baud_offset:
            baud_ = value;
            service_tx();
            update_irq(interrupts);
            return true;
        default:
            return false;
        }
    }

    auto advance_cpu_cycles(std::uint32_t cycles,
        InterruptController& interrupts) noexcept -> void {
        // A host may have drained the output queue since the previous CPU tick.
        // Retry a queued byte before consuming this tick's cycles.
        service_tx();
        update_irq(interrupts);
        while (cycles != 0U && tx_busy_) {
            auto step = cycles;
            if (tx_start_remaining_ != 0U)
                step = std::min(step, tx_start_remaining_);
            step = std::min(step, tx_transfer_remaining_);
            if (step == 0U) break;

            cycles -= step;
            tx_transfer_remaining_ -= step;
            if (tx_start_remaining_ != 0U) {
                tx_start_remaining_ -= step;
                if (tx_start_remaining_ == 0U) {
                    tx_ready_ = true;
                    update_irq(interrupts);
                }
            }

            if (tx_transfer_remaining_ == 0U) {
                if (tx_count_ == tx_output_.size()) {
                    tx_transfer_remaining_ = 1U;
                    return;
                }
                const auto tail = (tx_head_ + tx_count_) % tx_output_.size();
                tx_output_[tail] = active_tx_data_;
                ++tx_count_;
                tx_busy_ = false;
                tx_ready_ = false;
                service_tx();
                update_irq(interrupts);
            }
        }
    }

    auto receive_byte(std::uint8_t value, InterruptController& interrupts,
        bool parity_error = false, bool framing_error = false) noexcept -> void {
        if ((control_ & rx_enable) == 0U) return;
        if (rx_count_ == fifo_capacity) {
            // The PS1 SIO1 replaces the newest (last) FIFO entry on overrun.
            // Older unread bytes retain their order.
            const auto newest = (rx_head_ + rx_count_ - 1U) % fifo_capacity;
            rx_fifo_[newest] = value;
            overrun_error_ = true;
            parity_error_ = parity_error_ || parity_error;
            framing_error_ = framing_error_ || framing_error;
            rx_input_level_ = false;
            update_irq(interrupts);
            return;
        }
        const auto tail = (rx_head_ + rx_count_) % fifo_capacity;
        rx_fifo_[tail] = value;
        ++rx_count_;
        parity_error_ = parity_error_ || parity_error;
        framing_error_ = framing_error_ || framing_error;
        rx_input_level_ = false;
        update_irq(interrupts);
    }

    auto set_cts(bool asserted, InterruptController& interrupts) noexcept -> void {
        cts_ = asserted;
        service_tx();
        update_irq(interrupts);
    }

    auto set_dsr(bool asserted, InterruptController& interrupts) noexcept -> void {
        dsr_ = asserted;
        update_irq(interrupts);
    }

    [[nodiscard]] auto pop_transmitted(std::uint8_t& value) noexcept -> bool {
        if (tx_count_ == 0U) return false;
        value = tx_output_[tx_head_];
        tx_head_ = (tx_head_ + 1U) % tx_output_.size();
        --tx_count_;
        return true;
    }

    auto reset() noexcept -> void {
        rx_fifo_.fill(0U);
        rx_head_ = 0U;
        rx_count_ = 0U;
        tx_output_.fill(0U);
        tx_head_ = 0U;
        tx_count_ = 0U;
        mode_ = 0U;
        control_ = 0U;
        misc_ = 0U;
        baud_ = 0U;
        tx_pending_data_ = 0U;
        tx_pending_valid_ = false;
        tx_pending_enable_latched_ = false;
        active_tx_data_ = 0U;
        tx_busy_ = false;
        tx_ready_ = false;
        tx_start_remaining_ = 0U;
        tx_transfer_remaining_ = 0U;
        parity_error_ = false;
        overrun_error_ = false;
        framing_error_ = false;
        rx_input_level_ = false;
        dsr_ = false;
        cts_ = false;
        irq_latched_ = false;
    }

private:
    static constexpr std::uint16_t tx_enable = 1U << 0U;
    static constexpr std::uint16_t rx_enable = 1U << 2U;
    static constexpr std::uint16_t rx_interrupt_enable = 1U << 11U;
    static constexpr std::uint16_t tx_interrupt_enable = 1U << 10U;
    static constexpr std::uint16_t dsr_interrupt_enable = 1U << 12U;
    // Preserve the documented DTR, BRK and RTS control outputs. ERRRST
    // remains a write-one pulse and is deliberately not stored.
    static constexpr std::uint16_t writable_control_mask = 0x1FAFU;
    static constexpr std::uint16_t readable_control_mask = 0x1FAFU;

    [[nodiscard]] auto baud_factor() const noexcept -> std::uint32_t {
        const auto code = static_cast<std::uint32_t>(mode_ & 0x0003U);
        if (code == 0U) return 0U; // SIO1 baud clock is stopped in mode 00.
        return code == 2U ? 16U : (code == 3U ? 64U : 1U);
    }

    [[nodiscard]] auto bit_period_cycles() const noexcept -> std::uint32_t {
        const auto factor = baud_factor();
        if (factor == 0U) return 0U;
        const auto scaled = static_cast<std::uint32_t>(baud_) * factor;
        return std::max<std::uint32_t>(scaled & ~1U, factor);
    }

    [[nodiscard]] auto frame_cycles() const noexcept -> std::uint32_t {
        const auto data_bits = 5U + static_cast<std::uint32_t>((mode_ >> 2U) & 0x03U);
        const auto parity_bits = (mode_ & (1U << 4U)) != 0U ? 1U : 0U;
        // SIO1 stop-bit encoding: 00/01 = 1 bit, 10 = 1.5 bits,
        // 11 = 2 bits. Work in half-bit units to retain 1.5-bit framing.
        constexpr std::array<std::uint32_t, 4U> stop_half_bits{2U, 2U, 3U, 4U};
        const auto stop_units = stop_half_bits[(mode_ >> 6U) & 0x03U];
        const auto half_bits = 2U * (1U + data_bits + parity_bits) + stop_units;
        const auto total = static_cast<std::uint64_t>(bit_period_cycles()) * half_bits / 2U;
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(
            total, std::numeric_limits<std::uint32_t>::max()));
    }

    auto service_tx() noexcept -> void {
        if (!tx_pending_valid_ || tx_busy_ ||
            tx_count_ == tx_output_.size() ||
            ((control_ & tx_enable) == 0U && !tx_pending_enable_latched_) || !cts_ ||
            bit_period_cycles() == 0U)
            return;
        active_tx_data_ = tx_pending_data_;
        tx_pending_valid_ = false;
        tx_pending_enable_latched_ = false;
        tx_busy_ = true;
        tx_ready_ = false;
        tx_start_remaining_ = bit_period_cycles();
        tx_transfer_remaining_ = frame_cycles();
    }

    [[nodiscard]] auto rx_threshold() const noexcept -> std::size_t {
        constexpr std::array<std::size_t, 4U> thresholds{1U, 2U, 4U, 8U};
        return thresholds[(control_ >> 8U) & 0x03U];
    }

    auto update_irq(InterruptController& interrupts) noexcept -> void {
        const bool rx_condition =
            (control_ & rx_interrupt_enable) != 0U && rx_count_ >= rx_threshold();
        const bool tx_condition =
            (control_ & tx_interrupt_enable) != 0U &&
            (control_ & tx_enable) != 0U && cts_ &&
            !tx_pending_valid_ && (!tx_busy_ || tx_ready_);
        const bool dsr_condition =
            (control_ & dsr_interrupt_enable) != 0U && dsr_;
        if ((rx_condition || tx_condition || dsr_condition) && !irq_latched_) {
            irq_latched_ = true;
            interrupts.request(irq_line);
        }
    }

    std::array<std::uint8_t, fifo_capacity> rx_fifo_{};
    std::array<std::uint8_t, tx_queue_capacity> tx_output_{};
    std::uint8_t tx_pending_data_{};
    bool tx_pending_valid_{};
    bool tx_pending_enable_latched_{};
    std::size_t tx_head_{};
    std::size_t tx_count_{};
    std::size_t rx_head_{};
    std::size_t rx_count_{};
    std::uint16_t mode_{};
    std::uint16_t control_{};
    std::uint16_t misc_{};
    std::uint16_t baud_{};
    std::uint32_t tx_start_remaining_{};
    std::uint32_t tx_transfer_remaining_{};
    std::uint8_t active_tx_data_{};
    bool tx_busy_{};
    bool tx_ready_{};
    bool parity_error_{};
    bool overrun_error_{};
    bool framing_error_{};
    bool rx_input_level_{};
    bool dsr_{};
    bool cts_{};
    bool irq_latched_{};
};

} // namespace nemesis::mips
