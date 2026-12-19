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
        if (packet_size_ != 0U) {
            packet_[packet_size_++] = value;
            if (packet_size_ == 3U) {
                execute_fill();
                packet_size_ = 0U;
            }
            return MemoryAccess::success;
        }

        const auto opcode = static_cast<std::uint8_t>(value >> 24U);
        if (opcode == 0x02U) {
            packet_[0] = value;
            packet_size_ = 1U;
            return MemoryAccess::success;
        }

        // Miscellaneous single-word commands.
        if (opcode == 0x00U || opcode == 0x01U || opcode == 0x1FU) {
            if (opcode == 0x1FU && interrupts_ != nullptr) {
                interrupts_->request(1U << 1U); // GPU IRQ1 (I_STAT bit 1)
            }
            // GP0(00h) NOP and GP0(01h) cache clear have no modeled side effect.
            return MemoryAccess::success;
        }
        if (opcode < 0x20U) return MemoryAccess::unmapped;

        // Drawing-environment commands E1..E6 are single-word registers.
        if (opcode >= 0xE1U && opcode <= 0xE6U) {
            environment_[static_cast<std::size_t>(opcode - 0xE1U)] = value;
            return MemoryAccess::success;
        }
        if (opcode == 0xE0U || opcode >= 0xE7U) {
            return MemoryAccess::unmapped;
        }

        // Polygon, line, rectangle and transfer groups are not implemented yet.
        return MemoryAccess::unmapped;
    }

    [[nodiscard]] auto vram() noexcept -> GpuVram& { return vram_; }
    [[nodiscard]] auto vram() const noexcept -> const GpuVram& { return vram_; }

    [[nodiscard]] auto drawing_environment(std::uint8_t opcode) const noexcept
        -> std::uint32_t {
        if (opcode < 0xE1U || opcode > 0xE6U) return 0U;
        return environment_[static_cast<std::size_t>(opcode - 0xE1U)];
    }

    auto reset() noexcept -> void {
        packet_.fill(0U);
        packet_size_ = 0U;
        environment_.fill(0U);
        vram_.clear();
    }

private:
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

    GpuVram vram_{};
    InterruptController* interrupts_{};
    std::array<std::uint32_t, 3U> packet_{};
    std::array<std::uint32_t, 6U> environment_{};
    std::uint8_t packet_size_{};
};

} // namespace nemesis::mips
