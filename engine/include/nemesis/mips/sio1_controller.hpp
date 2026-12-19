#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include <nemesis/mips/interrupt_controller.hpp>

namespace nemesis::mips {

// Register/FIFO model for the PS1 asynchronous serial port (SIO1).
// UART bit timing and host transport are intentionally external.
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
        if ((control_ & tx_enable) != 0U && cts_ && !pending_tx_) value |= 1U << 0U;
        if (rx_count_ != 0U) value |= 1U << 1U;
        if ((control_ & tx_enable) != 0U && cts_ && !pending_tx_) value |= 1U << 2U;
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

    auto write_data(std::uint8_t value) noexcept -> void {
        if (pending_tx_) pending_tx_data_ = value;
        else {
            pending_tx_data_ = value;
            pending_tx_ = true;
        }
        service_tx();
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
            return true;
        default:
            return false;
        }
    }

    auto receive_byte(std::uint8_t value, InterruptController& interrupts,
        bool parity_error = false, bool framing_error = false) noexcept -> void {
        if ((control_ & rx_enable) == 0U) return;
        if (rx_count_ == fifo_capacity) {
            overrun_error_ = true;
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
        service_tx();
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
        pending_tx_data_ = 0U;
        pending_tx_ = false;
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
    static constexpr std::uint16_t writable_control_mask = 0x1F87U;
    static constexpr std::uint16_t readable_control_mask = 0x3F87U;

    [[nodiscard]] auto rx_threshold() const noexcept -> std::size_t {
        constexpr std::array<std::size_t, 4U> thresholds{1U, 2U, 4U, 8U};
        return thresholds[(control_ >> 8U) & 0x03U];
    }

    auto service_tx() noexcept -> void {
        if (!pending_tx_ || (control_ & tx_enable) == 0U || !cts_ ||
            tx_count_ == tx_output_.size()) return;
        const auto tail = (tx_head_ + tx_count_) % tx_output_.size();
        tx_output_[tail] = pending_tx_data_;
        ++tx_count_;
        pending_tx_ = false;
    }

    auto update_irq(InterruptController& interrupts) noexcept -> void {
        const bool rx_condition =
            (control_ & rx_interrupt_enable) != 0U && rx_count_ >= rx_threshold();
        const bool tx_condition =
            (control_ & tx_interrupt_enable) != 0U &&
            (control_ & tx_enable) != 0U && cts_;
        const bool dsr_condition =
            (control_ & dsr_interrupt_enable) != 0U && dsr_;
        if ((rx_condition || tx_condition || dsr_condition) && !irq_latched_) {
            irq_latched_ = true;
            interrupts.request(irq_line);
        }
    }

    std::array<std::uint8_t, fifo_capacity> rx_fifo_{};
    std::array<std::uint8_t, tx_queue_capacity> tx_output_{};
    std::size_t tx_head_{};
    std::size_t tx_count_{};
    std::size_t rx_head_{};
    std::size_t rx_count_{};
    std::uint16_t mode_{};
    std::uint16_t control_{};
    std::uint16_t misc_{};
    std::uint16_t baud_{};
    std::uint8_t pending_tx_data_{};
    bool pending_tx_{};
    bool parity_error_{};
    bool overrun_error_{};
    bool framing_error_{};
    bool rx_input_level_{};
    bool dsr_{};
    bool cts_{};
    bool irq_latched_{};
};

} // namespace nemesis::mips
