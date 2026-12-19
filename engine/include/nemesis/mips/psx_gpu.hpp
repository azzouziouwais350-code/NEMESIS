#pragma once

#include <nemesis/mips/gpu_dma_sink.hpp>
#include <nemesis/mips/interrupt_controller.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <vector>

namespace nemesis::mips {

// 1 MiB PS1 console VRAM, exposed as 1024 x 512 16-bit pixels.
// Coordinates wrap at the physical VRAM edges.
class GpuVram final {
public:
    static constexpr std::uint32_t width = 1024U;
    static constexpr std::uint32_t height = 512U;
    static constexpr std::size_t pixel_count =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height);

    GpuVram() : pixels_(pixel_count, 0U) {}

    [[nodiscard]] auto read_pixel(std::uint32_t x, std::uint32_t y) const noexcept
        -> std::uint16_t {
        x &= width - 1U;
        y &= height - 1U;
        return pixels_[static_cast<std::size_t>(y) * width + x];
    }

    auto write_pixel(std::uint32_t x, std::uint32_t y, std::uint16_t value) noexcept
        -> void {
        x &= width - 1U;
        y &= height - 1U;
        pixels_[static_cast<std::size_t>(y) * width + x] = value;
    }

    auto clear(std::uint16_t value = 0U) noexcept -> void {
        std::fill(pixels_.begin(), pixels_.end(), value);
    }

private:
    std::vector<std::uint16_t> pixels_;
};

// Deliberately small GP0 command processor. It is a real sink for the supported
// commands below, not a claim of complete PS1 GPU or rasterizer compatibility.
class PsxGpu final : public GpuDmaSink {
public:
    explicit PsxGpu(InterruptController* interrupts = nullptr) noexcept
        : interrupts_(interrupts) {}

    auto set_interrupt_controller(InterruptController* interrupts) noexcept -> void {
        interrupts_ = interrupts;
    }

    [[nodiscard]] auto write_gp0(std::uint32_t value) noexcept
        -> MemoryAccess override {
        if (cpu_to_vram_active_) {
            consume_cpu_to_vram_word(value);
            return MemoryAccess::success;
        }
        if (packet_size_ != 0U) {
            if (packet_size_ >= packet_.size()) {
                packet_size_ = 0U;
                packet_expected_ = 0U;
                return MemoryAccess::unmapped;
            }
            packet_[packet_size_++] = value;
            if (packet_size_ == packet_expected_) {
                const auto opcode = static_cast<std::uint8_t>(packet_[0] >> 24U);
                MemoryAccess result = MemoryAccess::success;
                if (opcode == 0x02U) {
                    execute_fill();
                } else if (opcode == 0xA0U) {
                    result = begin_cpu_to_vram();
                } else if (opcode == 0xC0U) {
                    result = begin_vram_to_cpu();
                } else {
                    result = execute_vram_copy();
                }
                packet_size_ = 0U;
                packet_expected_ = 0U;
                return result;
            }
            return MemoryAccess::success;
        }

        const auto opcode = static_cast<std::uint8_t>(value >> 24U);
        if (opcode == 0x02U || (opcode & 0xE0U) == 0x80U ||
            opcode == 0xA0U || opcode == 0xC0U) {
            packet_[0] = value;
            packet_size_ = 1U;
            packet_expected_ = (opcode == 0x02U || opcode == 0xA0U ||
                opcode == 0xC0U) ? 3U : 4U;
            return MemoryAccess::success;
        }

        // Miscellaneous single-word commands.
        if (opcode == 0x00U || opcode == 0x01U || opcode == 0x1FU) {
            if (opcode == 0x1FU) {
                gpu_irq_pending_ = true;
                if (interrupts_ != nullptr)
                    interrupts_->request(1U << 1U); // GPU IRQ1 (I_STAT bit 1)
            }
            // GP0(00h) NOP and GP0(01h) cache clear have no modeled side effect.
            return MemoryAccess::success;
        }
        if (opcode >= 0x03U && opcode <= 0x1EU)
            return MemoryAccess::success;

        // Drawing-environment commands E1..E6 are single-word registers.
        if (opcode >= 0xE1U && opcode <= 0xE6U) {
            environment_[static_cast<std::size_t>(opcode - 0xE1U)] = value;
            return MemoryAccess::success;
        }
        if (opcode == 0xE0U || opcode >= 0xE7U) {
            return MemoryAccess::success;
        }

        // GP0(80h..9Fh): VRAM-to-VRAM rectangle copy.
        // GP0(A0h) CPU-to-VRAM uploads are handled by the streaming state above.
        // Other polygon, line, rectangle and transfer groups are not implemented.
        return MemoryAccess::unmapped;
    }

    [[nodiscard]] auto write_gp1(std::uint32_t value) noexcept
        -> MemoryAccess {
        const auto command = static_cast<std::uint8_t>(value >> 24U);
        const auto parameter = value & 0x00FFFFFFU;
        switch (command) {
        case 0x00U: // Reset GPU (VRAM contents are preserved).
            clear_command_state();
            environment_.fill(0U);
            acknowledge_gpu_irq();
            display_disabled_ = true;
            dma_direction_ = 0U;
            display_start_ = 0U;
            horizontal_range_ = 0x00C00200U;
            vertical_range_ = 0x00040010U;
            display_mode_ = 0U;
            return MemoryAccess::success;
        case 0x01U: // Reset command buffer.
            clear_command_state();
            return MemoryAccess::success;
        case 0x02U: // Acknowledge IRQ1.
            acknowledge_gpu_irq();
            return MemoryAccess::success;
        case 0x03U:
            display_disabled_ = (parameter & 1U) != 0U;
            return MemoryAccess::success;
        case 0x04U:
            dma_direction_ = static_cast<std::uint8_t>(parameter & 0x3U);
            return MemoryAccess::success;
        case 0x05U:
            display_start_ = parameter & 0x0007FFFFU;
            return MemoryAccess::success;
        case 0x06U:
            horizontal_range_ = parameter;
            return MemoryAccess::success;
        case 0x07U:
            vertical_range_ = parameter & 0x000FFFFFU;
            return MemoryAccess::success;
        case 0x08U:
            display_mode_ = parameter & 0x7FFU;
            return MemoryAccess::success;
        default:
            return MemoryAccess::unmapped;
        }
    }

    [[nodiscard]] auto read_gp1_status() const noexcept -> std::uint32_t {
        std::uint32_t status = environment_[0] & 0x7FFU;
        status |= (environment_[5] & 0x1U) << 11U;
        status |= ((environment_[5] >> 1U) & 0x1U) << 12U;
        if ((display_mode_ & (1U << 5U)) == 0U) status |= 1U << 13U;
        status |= ((display_mode_ >> 7U) & 0x1U) << 14U;
        status |= ((environment_[0] >> 11U) & 0x1U) << 15U;
        status |= ((display_mode_ >> 6U) & 0x1U) << 16U;
        status |= (display_mode_ & 0x3U) << 17U;
        status |= ((display_mode_ >> 2U) & 0x1U) << 19U;
        status |= ((display_mode_ >> 3U) & 0x1U) << 20U;
        status |= ((display_mode_ >> 4U) & 0x1U) << 21U;
        status |= ((display_mode_ >> 5U) & 0x1U) << 22U;
        if (display_disabled_) status |= 1U << 23U;
        if (gpu_irq_pending_) status |= 1U << 24U;

        const bool command_ready = packet_size_ == 0U &&
            !cpu_to_vram_active_ && !vram_to_cpu_active_;
        const bool dma_block_ready = command_ready || cpu_to_vram_active_;
        const bool read_ready = vram_to_cpu_active_;
        bool dma_request = false;
        if (dma_direction_ == 1U) dma_request = true; // FIFO not full (no FIFO model).
        else if (dma_direction_ == 2U) dma_request = dma_block_ready;
        else if (dma_direction_ == 3U) dma_request = read_ready;
        if (dma_request) status |= 1U << 25U;
        if (command_ready) status |= 1U << 26U;
        if (read_ready) status |= 1U << 27U;
        if (dma_block_ready) status |= 1U << 28U;
        status |= static_cast<std::uint32_t>(dma_direction_) << 29U;
        return status;
    }

    [[nodiscard]] auto read_gpuread(std::uint32_t& value) noexcept
        -> MemoryAccess {
        if (!vram_to_cpu_active_) return MemoryAccess::unmapped;

        const auto read_pixel = [this]() noexcept -> std::uint16_t {
            const auto consumed =
                total_vram_to_cpu_pixels_ - vram_to_cpu_pixels_remaining_;
            const auto column = consumed % vram_to_cpu_width_;
            const auto row = consumed / vram_to_cpu_width_;
            const auto x = (vram_to_cpu_x_ + column) & 0x3FFU;
            const auto y = (vram_to_cpu_y_ + row) & 0x1FFU;
            const auto pixel = vram_.read_pixel(x, y);
            --vram_to_cpu_pixels_remaining_;
            if (vram_to_cpu_pixels_remaining_ == 0U)
                vram_to_cpu_active_ = false;
            return pixel;
        };

        const auto low = read_pixel();
        const auto high = vram_to_cpu_active_ ? read_pixel() : 0U;
        value = static_cast<std::uint32_t>(low) |
            (static_cast<std::uint32_t>(high) << 16U);
        return MemoryAccess::success;
    }

    [[nodiscard]] auto vram() noexcept -> GpuVram& { return vram_; }
    [[nodiscard]] auto vram() const noexcept -> const GpuVram& { return vram_; }

    [[nodiscard]] auto drawing_environment(std::uint8_t opcode) const noexcept
        -> std::uint32_t {
        if (opcode < 0xE1U || opcode > 0xE6U) return 0U;
        return environment_[static_cast<std::size_t>(opcode - 0xE1U)];
    }

    auto reset() noexcept -> void {
        clear_command_state();
        environment_.fill(0U);
        acknowledge_gpu_irq();
        display_disabled_ = true;
        dma_direction_ = 0U;
        display_start_ = 0U;
        horizontal_range_ = 0x00C00200U;
        vertical_range_ = 0x00040010U;
        display_mode_ = 0U;
        vram_.clear();
    }

private:
    auto clear_command_state() noexcept -> void {
        packet_.fill(0U);
        packet_size_ = 0U;
        packet_expected_ = 0U;
        cpu_to_vram_active_ = false;
        cpu_to_vram_x_ = 0U;
        cpu_to_vram_y_ = 0U;
        cpu_to_vram_width_ = 0U;
        cpu_to_vram_pixels_remaining_ = 0U;
        total_cpu_to_vram_pixels_ = 0U;
        vram_to_cpu_active_ = false;
        vram_to_cpu_x_ = 0U;
        vram_to_cpu_y_ = 0U;
        vram_to_cpu_width_ = 0U;
        vram_to_cpu_pixels_remaining_ = 0U;
        total_vram_to_cpu_pixels_ = 0U;
    }

    auto acknowledge_gpu_irq() noexcept -> void {
        gpu_irq_pending_ = false;
        if (interrupts_ != nullptr) interrupts_->write_status(0xFFFD_U);
    }
    [[nodiscard]] auto begin_cpu_to_vram() noexcept -> MemoryAccess {
        const auto destination = packet_[1];
        const auto dimensions = packet_[2];
        cpu_to_vram_x_ = destination & 0x3FFU;
        cpu_to_vram_y_ = (destination >> 16U) & 0x1FFU;
        const auto raw_width = dimensions & 0x3FFU;
        const auto raw_height = (dimensions >> 16U) & 0x1FFU;
        cpu_to_vram_width_ = raw_width == 0U ? 1024U : raw_width;
        const auto height = raw_height == 0U ? 512U : raw_height;
        cpu_to_vram_pixels_remaining_ = cpu_to_vram_width_ * height;
        total_cpu_to_vram_pixels_ = cpu_to_vram_pixels_remaining_;
        cpu_to_vram_active_ = cpu_to_vram_pixels_remaining_ != 0U;
        return MemoryAccess::success;
    }

    [[nodiscard]] auto begin_vram_to_cpu() noexcept -> MemoryAccess {
        const auto source = packet_[1];
        const auto dimensions = packet_[2];
        vram_to_cpu_x_ = source & 0x3FFU;
        vram_to_cpu_y_ = (source >> 16U) & 0x1FFU;
        const auto raw_width = dimensions & 0x3FFU;
        const auto raw_height = (dimensions >> 16U) & 0x1FFU;
        vram_to_cpu_width_ = raw_width == 0U ? 1024U : raw_width;
        const auto height = raw_height == 0U ? 512U : raw_height;
        vram_to_cpu_pixels_remaining_ = vram_to_cpu_width_ * height;
        total_vram_to_cpu_pixels_ = vram_to_cpu_pixels_remaining_;
        vram_to_cpu_active_ = vram_to_cpu_pixels_remaining_ != 0U;
        return MemoryAccess::success;
    }

    auto consume_cpu_to_vram_word(std::uint32_t value) noexcept -> void {
        const auto write_pixel = [this](std::uint16_t pixel) noexcept {
            if (!cpu_to_vram_active_) return;
            const auto consumed =
                total_cpu_to_vram_pixels_ - cpu_to_vram_pixels_remaining_;
            const auto column = consumed % cpu_to_vram_width_;
            const auto row = consumed / cpu_to_vram_width_;
            const auto x = (cpu_to_vram_x_ + column) & 0x3FFU;
            const auto y = (cpu_to_vram_y_ + row) & 0x1FFU;
            const auto mask = environment_[5] & 0x3U;
            if ((mask & 0x2U) == 0U ||
                (vram_.read_pixel(x, y) & 0x8000U) == 0U) {
                if ((mask & 0x1U) != 0U)
                    pixel = static_cast<std::uint16_t>(pixel | 0x8000U);
                vram_.write_pixel(x, y, pixel);
            }
            --cpu_to_vram_pixels_remaining_;
            if (cpu_to_vram_pixels_remaining_ == 0U)
                cpu_to_vram_active_ = false;
        };
        write_pixel(static_cast<std::uint16_t>(value & 0xFFFFU));
        if (cpu_to_vram_active_)
            write_pixel(static_cast<std::uint16_t>(value >> 16U));
    }

    auto execute_fill() noexcept -> void {
        const auto color_word = packet_[0];
        const auto position = packet_[1];
        const auto dimensions = packet_[2];

        const auto red = (color_word >> 3U) & 0x1FU;
        const auto green = (color_word >> 11U) & 0x1FU;
        const auto blue = (color_word >> 19U) & 0x1FU;
        const auto color = static_cast<std::uint16_t>(
            red | (green << 5U) | (blue << 10U));

        const auto x = (position & 0xFFFFU) & 0x3F0U;
        const auto y = (position >> 16U) & 0x1FFU;
        const auto raw_width = dimensions & 0x3FFU;
        const auto width_pixels = (raw_width + 0x0FU) & ~0x0FU;
        const auto height_pixels = (dimensions >> 16U) & 0x1FFU;

        if (raw_width == 0U || height_pixels == 0U) return;

        for (std::uint32_t row = 0U; row < height_pixels; ++row) {
            for (std::uint32_t column = 0U; column < width_pixels; ++column) {
                vram_.write_pixel(x + column, y + row, color);
            }
        }
    }

    [[nodiscard]] auto execute_vram_copy() noexcept -> MemoryAccess {
        const auto source = packet_[1];
        const auto destination = packet_[2];
        const auto dimensions = packet_[3];
        const auto source_x = source & 0x3FFU;
        const auto source_y = (source >> 16U) & 0x1FFU;
        const auto destination_x = destination & 0x3FFU;
        const auto destination_y = (destination >> 16U) & 0x1FFU;
        const auto raw_width = dimensions & 0x3FFU;
        const auto raw_height = (dimensions >> 16U) & 0x1FFU;
        const auto copy_width = raw_width == 0U ? 1024U : raw_width;
        const auto copy_height = raw_height == 0U ? 512U : raw_height;

        // Snapshot the source rectangle before writing so overlapping blits
        // have deterministic copy semantics. The maximum allocation is 1 MiB.
        std::vector<std::uint16_t> pixels;
        try {
            pixels.resize(static_cast<std::size_t>(copy_width) * copy_height);
        } catch (...) {
            return MemoryAccess::unmapped;
        }

        for (std::uint32_t row = 0U; row < copy_height; ++row) {
            for (std::uint32_t column = 0U; column < copy_width; ++column) {
                pixels[static_cast<std::size_t>(row) * copy_width + column] =
                    vram_.read_pixel(source_x + column, source_y + row);
            }
        }

        const auto mask = environment_[5] & 0x3U;
        const bool set_mask = (mask & 0x1U) != 0U;
        const bool check_mask = (mask & 0x2U) != 0U;
        for (std::uint32_t row = 0U; row < copy_height; ++row) {
            for (std::uint32_t column = 0U; column < copy_width; ++column) {
                const auto x = (destination_x + column) & 0x3FFU;
                const auto y = (destination_y + row) & 0x1FFU;
                if (check_mask && (vram_.read_pixel(x, y) & 0x8000U) != 0U)
                    continue;
                auto pixel = pixels[static_cast<std::size_t>(row) * copy_width + column];
                if (set_mask) pixel = static_cast<std::uint16_t>(pixel | 0x8000U);
                vram_.write_pixel(x, y, pixel);
            }
        }
        return MemoryAccess::success;
    }

    GpuVram vram_{};
    InterruptController* interrupts_{};
    std::array<std::uint32_t, 4U> packet_{};
    std::array<std::uint32_t, 6U> environment_{};
    std::uint8_t packet_size_{};
    std::uint8_t packet_expected_{};
    bool cpu_to_vram_active_{};
    std::uint32_t cpu_to_vram_x_{};
    std::uint32_t cpu_to_vram_y_{};
    std::uint32_t cpu_to_vram_width_{};
    std::uint32_t cpu_to_vram_pixels_remaining_{};
    std::uint32_t total_cpu_to_vram_pixels_{};
    bool vram_to_cpu_active_{};
    std::uint32_t vram_to_cpu_x_{};
    std::uint32_t vram_to_cpu_y_{};
    std::uint32_t vram_to_cpu_width_{};
    std::uint32_t vram_to_cpu_pixels_remaining_{};
    std::uint32_t total_vram_to_cpu_pixels_{};
    bool gpu_irq_pending_{};
    bool display_disabled_{true};
    std::uint8_t dma_direction_{};
    std::uint32_t display_start_{};
    std::uint32_t horizontal_range_{0x00C00200U};
    std::uint32_t vertical_range_{0x00040010U};
    std::uint32_t display_mode_{};
};

} // namespace nemesis::mips
