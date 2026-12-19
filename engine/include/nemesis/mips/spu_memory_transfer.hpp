#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include <nemesis/mips/spu_ram.hpp>

namespace nemesis::mips {

// SPU sound-RAM transfer endpoint: manual CPU writes and synchronous DMA4
// block reads/writes. Transfer timing and FIFO/DREQ backpressure are not modeled.
class SpuMemoryTransfer final {
public:
    static constexpr std::size_t fifo_capacity = 32U;
    static constexpr std::uint16_t normal_transfer_type = 0x0004U;
    static constexpr std::uint16_t manual_write_mode = 0x0010U;
    static constexpr std::uint16_t dma_write_mode = 0x0020U;
    static constexpr std::uint16_t dma_read_mode = 0x0030U;

    explicit SpuMemoryTransfer(SpuRam& ram) noexcept : ram_(ram) {}

    auto set_transfer_address(std::uint16_t address) noexcept -> void {
        transfer_address_ = address;
        current_address_ = (static_cast<std::uint32_t>(address) << 3U) &
            SpuRam::address_mask;
    }

    auto write_transfer_control(std::uint16_t value) noexcept -> bool {
        // RAM_CTRL is retained verbatim; only the 512 KiB normal mode is
        // currently supported by manual/DMA transfers. Capture-buffer writes
        // are separately gated by RAM_CTRL bits 3-2.
        transfer_control_ = value;
        return true;
    }

    auto write_spu_control(std::uint16_t value) noexcept -> void {
        spu_control_ = value;
        if ((spu_control_ & 0x0040U) == 0U) irq_flag_ = false;
        if ((spu_control_ & 0x0030U) == manual_write_mode &&
            transfer_control_ == normal_transfer_type) {
            flush_fifo();
        }
    }

    auto write_fifo(std::uint16_t value) noexcept -> bool {
        if (fifo_size_ == fifo_capacity) return false;
        fifo_[fifo_size_++] = value;
        if ((spu_control_ & 0x0030U) == manual_write_mode &&
            transfer_control_ == normal_transfer_type) {
            flush_fifo();
        }
        return true;
    }

    [[nodiscard]] auto transfer_address() const noexcept -> std::uint16_t {
        return transfer_address_;
    }
    [[nodiscard]] auto spu_control() const noexcept -> std::uint16_t {
        return spu_control_;
    }
    [[nodiscard]] auto transfer_control() const noexcept -> std::uint16_t {
        return transfer_control_;
    }
    [[nodiscard]] auto status() const noexcept -> std::uint16_t {
        // The applied control bits are exposed immediately; no transfer busy
        // or DMA request timing is synthesized by this minimal implementation.
        return static_cast<std::uint16_t>((spu_control_ & 0x003FU) |
            (irq_flag_ ? 0x0040U : 0U));
    }
    auto set_irq_flag() noexcept -> void { irq_flag_ = true; }

    [[nodiscard]] auto irq_flag() const noexcept -> bool { return irq_flag_; }

    [[nodiscard]] auto dma_write_enabled() const noexcept -> bool {
        return (spu_control_ & 0x0030U) == dma_write_mode &&
            transfer_control_ == normal_transfer_type;
    }
    [[nodiscard]] auto dma_read_enabled() const noexcept -> bool {
        return (spu_control_ & 0x0030U) == dma_read_mode &&
            transfer_control_ == normal_transfer_type;
    }
    auto dma_write_word(std::uint32_t value) noexcept -> bool {
        if (!dma_write_enabled()) return false;
        ram_.write_spu16(current_address_, static_cast<std::uint16_t>(value));
        ram_.write_spu16(current_address_ + 2U, static_cast<std::uint16_t>(value >> 16U));
        current_address_ = (current_address_ + 4U) & SpuRam::address_mask;
        return true;
    }
    [[nodiscard]] auto dma_read_word(std::uint32_t& value) const noexcept -> bool {
        if (!dma_read_enabled()) return false;
        value = static_cast<std::uint32_t>(ram_.read_spu16(current_address_)) |
            (static_cast<std::uint32_t>(ram_.read_spu16(current_address_ + 2U)) << 16U);
        return true;
    }
    auto advance_dma_read_address() noexcept -> void {
        current_address_ = (current_address_ + 4U) & SpuRam::address_mask;
    }
    [[nodiscard]] auto fifo_size() const noexcept -> std::size_t {
        return fifo_size_;
    }
    [[nodiscard]] auto current_address() const noexcept -> std::uint32_t {
        return current_address_;
    }

    auto reset() noexcept -> void {
        transfer_address_ = 0U;
        current_address_ = 0U;
        spu_control_ = 0U;
        transfer_control_ = normal_transfer_type;
        fifo_size_ = 0U;
        fifo_ = {};
        irq_flag_ = false;
    }

private:
    auto flush_fifo() noexcept -> void {
        for (std::size_t i = 0U; i < fifo_size_; ++i) {
            ram_.write_spu16(current_address_, fifo_[i]);
            current_address_ = (current_address_ + 2U) & SpuRam::address_mask;
        }
        fifo_size_ = 0U;
    }

    SpuRam& ram_;
    std::array<std::uint16_t, fifo_capacity> fifo_{};
    std::uint32_t current_address_{};
    std::uint16_t transfer_address_{};
    std::uint16_t spu_control_{};
    std::uint16_t transfer_control_{normal_transfer_type};
    std::size_t fifo_size_{};
    bool irq_flag_{};
};

} // namespace nemesis::mips
