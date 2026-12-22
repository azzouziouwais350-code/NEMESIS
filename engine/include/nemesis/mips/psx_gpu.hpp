#pragma once

#include <nemesis/mips/gpu_dma_sink.hpp>
#include <nemesis/mips/interrupt_controller.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <cstdlib>
#include <vector>

namespace nemesis::mips {

// Display-mode fields relevant to the GPU dot-clock input. The output standard
// selected in GP1(08h) is not the physical console oscillator region.
struct PsxGpuVideoMode final {
    std::uint16_t horizontal_resolution{256U};
    std::uint8_t dot_clock_divider{10U};
    bool pal_output{};
    bool interlaced{};
    bool high_vertical_resolution{};
};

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

// Functional subset of the PS1 GP0/GP1 command processor. Rasterization rules
// remain approximate until validated against hardware/reference test vectors.
class PsxGpu final : public GpuDmaSink {
public:
    explicit PsxGpu(InterruptController* interrupts = nullptr) noexcept
        : interrupts_(interrupts) {}

    auto set_interrupt_controller(InterruptController* interrupts) noexcept -> void {
        interrupts_ = interrupts;
    }

    [[nodiscard]] auto write_gp0(std::uint32_t value) noexcept
        -> MemoryAccess override {
        if (gouraud_polyline_active_) {
            if (gouraud_polyline_expect_vertex_) {
                if (gouraud_polyline_vertices_.size() >= 4096U) {
                    clear_gouraud_polyline();
                    return MemoryAccess::unmapped;
                }
                try {
                    gouraud_polyline_vertices_.push_back({
                        decode_line_point(value), gouraud_polyline_pending_color_});
                } catch (...) {
                    clear_gouraud_polyline();
                    return MemoryAccess::unmapped;
                }
                gouraud_polyline_expect_vertex_ = false;
                return MemoryAccess::success;
            }
            if ((value & 0xF000F000U) == 0x50005000U) {
                if (gouraud_polyline_vertices_.size() < 2U) {
                    clear_gouraud_polyline();
                    return MemoryAccess::unmapped;
                }
                for (std::size_t i = 1U; i < gouraud_polyline_vertices_.size(); ++i) {
                    const auto& first = gouraud_polyline_vertices_[i - 1U];
                    const auto& second = gouraud_polyline_vertices_[i];
                    draw_gouraud_line(first.point, second.point,
                                      first.color, second.color,
                                      gouraud_polyline_semitransparent_);
                }
                clear_gouraud_polyline();
                return MemoryAccess::success;
            }
            gouraud_polyline_pending_color_ = value & 0x00FFFFFFU;
            gouraud_polyline_expect_vertex_ = true;
            return MemoryAccess::success;
        }
        if (polyline_active_) {
            if ((value & 0xF000F000U) == 0x50005000U) {
                if (polyline_points_.size() < 2U) {
                    polyline_active_ = false;
                    polyline_points_.clear();
                    return MemoryAccess::unmapped;
                }
                for (std::size_t i = 1U; i < polyline_points_.size(); ++i)
                    draw_flat_line(polyline_points_[i - 1U],
                                   polyline_points_[i], polyline_color_,
                                   polyline_semitransparent_);
                polyline_active_ = false;
                polyline_points_.clear();
                return MemoryAccess::success;
            }
            if (polyline_points_.size() >= 4096U) {
                polyline_active_ = false;
                polyline_points_.clear();
                return MemoryAccess::unmapped;
            }
            try {
                polyline_points_.push_back(decode_line_point(value));
            } catch (...) {
                polyline_active_ = false;
                polyline_points_.clear();
                return MemoryAccess::unmapped;
            }
            return MemoryAccess::success;
        }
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
                } else if (opcode >= 0x20U && opcode <= 0x3FU) {
                    result = (opcode == 0x30U || opcode == 0x32U ||
                              opcode == 0x38U || opcode == 0x3AU)
                        ? execute_gouraud_polygon()
                        : ((opcode >= 0x34U && opcode <= 0x37U) ||
                           (opcode >= 0x3CU && opcode <= 0x3FU))
                            ? execute_gouraud_textured_polygon()
                            : execute_flat_polygon();
                } else if (opcode >= 0x60U && opcode <= 0x7FU) {
                    result = execute_flat_rectangle();
                } else if (opcode == 0x40U || opcode == 0x42U) {
                    result = execute_flat_line();
                } else if (opcode == 0x50U || opcode == 0x52U) {
                    result = execute_gouraud_line();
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
            opcode == 0xA0U || opcode == 0xC0U ||
            (opcode >= 0x20U && opcode <= 0x3FU) ||
            (opcode >= 0x60U && opcode <= 0x7FU) ||
            opcode == 0x40U || opcode == 0x42U || opcode == 0x48U || opcode == 0x4AU ||
            opcode == 0x50U || opcode == 0x52U || opcode == 0x58U || opcode == 0x5AU) {
            const bool textured_rectangle = (opcode >= 0x64U && opcode <= 0x67U) ||
                (opcode >= 0x6CU && opcode <= 0x6FU) ||
                (opcode >= 0x74U && opcode <= 0x77U) ||
                (opcode >= 0x7CU && opcode <= 0x7FU);
            const bool textured_polygon = (opcode >= 0x24U && opcode <= 0x27U) ||
                (opcode >= 0x2CU && opcode <= 0x2FU);
            const bool gouraud_textured_polygon =
                (opcode >= 0x34U && opcode <= 0x37U) ||
                (opcode >= 0x3CU && opcode <= 0x3FU);
            const bool flat_rectangle = opcode == 0x60U || opcode == 0x62U ||
                opcode == 0x68U || opcode == 0x6AU || opcode == 0x70U ||
                opcode == 0x72U || opcode == 0x78U || opcode == 0x7AU;
            if (opcode >= 0x60U && opcode <= 0x7FU &&
                !textured_rectangle && !flat_rectangle)
                return MemoryAccess::unmapped;
            const bool semitransparent_flat_rectangle = opcode == 0x62U ||
                opcode == 0x6AU || opcode == 0x72U || opcode == 0x7AU;
            const bool semitransparent_flat_polygon = opcode == 0x22U ||
                opcode == 0x2AU || opcode == 0x32U || opcode == 0x3AU;
            if (((opcode >= 0x20U && opcode <= 0x3FU) ||
                 (opcode >= 0x60U && opcode <= 0x7FU)) &&
                (opcode & 0x06U) != 0U &&
                !textured_rectangle && !textured_polygon &&
                !gouraud_textured_polygon && !semitransparent_flat_rectangle && !semitransparent_flat_polygon)
                return MemoryAccess::unmapped;
            if (opcode >= 0x20U && opcode <= 0x3FU &&
                opcode != 0x20U && opcode != 0x22U &&
                opcode != 0x28U && opcode != 0x2AU &&
                opcode != 0x30U && opcode != 0x32U &&
                opcode != 0x38U && opcode != 0x3AU &&
                !textured_polygon && !gouraud_textured_polygon)
                return MemoryAccess::unmapped;
            if (opcode == 0x48U || opcode == 0x4AU) {
                polyline_active_ = true;
                polyline_semitransparent_ = (opcode & 2U) != 0U;
                polyline_color_ = value & 0x00FFFFFFU;
                polyline_points_.clear();
                return MemoryAccess::success;
            }
            if (opcode == 0x58U || opcode == 0x5AU) {
                gouraud_polyline_active_ = true;
                gouraud_polyline_semitransparent_ = (opcode & 2U) != 0U;
                gouraud_polyline_expect_vertex_ = true;
                gouraud_polyline_pending_color_ = value & 0x00FFFFFFU;
                gouraud_polyline_vertices_.clear();
                return MemoryAccess::success;
            }
            packet_[0] = value;
            packet_size_ = 1U;
            if (opcode == 0x02U || opcode == 0xA0U || opcode == 0xC0U)
                packet_expected_ = 3U;
            else if (opcode >= 0x20U && opcode <= 0x3FU) {
                if (opcode == 0x30U || opcode == 0x32U) packet_expected_ = 6U;
                else if (opcode == 0x38U || opcode == 0x3AU) packet_expected_ = 8U;
                else if (opcode >= 0x34U && opcode <= 0x37U) packet_expected_ = 9U;
                else if (opcode >= 0x3CU && opcode <= 0x3FU) packet_expected_ = 12U;
                else if (opcode == 0x24U || opcode == 0x25U || opcode == 0x26U || opcode == 0x27U)
                    packet_expected_ = 7U;
                else if (opcode == 0x2CU || opcode == 0x2DU || opcode == 0x2EU || opcode == 0x2FU)
                    packet_expected_ = 9U;
                else packet_expected_ = (opcode & 0x08U) != 0U ? 5U : 4U;
            }
            else if (opcode >= 0x60U && opcode <= 0x7FU) {
                if ((opcode & 0xFCU) == 0x64U) packet_expected_ = 4U;
                else if ((opcode & 0xFCU) == 0x6CU ||
                         (opcode & 0xFCU) == 0x74U ||
                         (opcode & 0xFCU) == 0x7CU) packet_expected_ = 3U;
                else packet_expected_ =
                    ((opcode >> 3U) & 0x3U) == 0U ? 3U : 2U;
            }
            else if (opcode == 0x40U || opcode == 0x42U)
                packet_expected_ = 3U;
            else
                packet_expected_ = 4U;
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
            if (opcode == 0xE3U) {
                draw_area_left_ = static_cast<std::uint16_t>(value & 0x3FFU);
                draw_area_top_ = static_cast<std::uint16_t>((value >> 10U) & 0x1FFU);
            } else if (opcode == 0xE4U) {
                draw_area_right_ = static_cast<std::uint16_t>(value & 0x3FFU);
                draw_area_bottom_ = static_cast<std::uint16_t>((value >> 10U) & 0x1FFU);
            } else if (opcode == 0xE5U) {
                drawing_offset_x_ = sign_extend_11(value & 0x7FFU);
                drawing_offset_y_ = sign_extend_11((value >> 11U) & 0x7FFU);
            }
            return MemoryAccess::success;
        }
        if (opcode == 0xE0U)
            return MemoryAccess::success;
        if (opcode >= 0xE7U)
            return MemoryAccess::unmapped;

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
            draw_area_left_ = 0U;
            draw_area_top_ = 0U;
            draw_area_right_ = 1023U;
            draw_area_bottom_ = 511U;
            drawing_offset_x_ = 0;
            drawing_offset_y_ = 0;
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
            if (command >= 0x10U && command <= 0x1FU) {
                latch_gpu_info(parameter);
                return MemoryAccess::success;
            }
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
        if (!vram_to_cpu_active_) {
            if (!gpuread_latch_valid_) return MemoryAccess::unmapped;
            value = gpuread_latch_;
            return MemoryAccess::success;
        }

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
        gpuread_latch_ = value;
        gpuread_latch_valid_ = true;
        return MemoryAccess::success;
    }

    // PS1 texture-page sampling primitive. Coordinates are 8-bit U/V values;
    // indexed texture formats resolve through the supplied CLUT coordinates.
    // A zero texel/index is transparent and is returned as zero.
    [[nodiscard]] auto sample_texture(
        std::uint16_t texture_page, std::uint16_t clut,
        std::uint8_t u, std::uint8_t v) const noexcept -> std::uint16_t {
        const auto page_x =
            static_cast<std::uint32_t>(texture_page & 0x0FU) * 64U;
        const auto page_y =
            static_cast<std::uint32_t>((texture_page >> 4U) & 0x1U) * 256U;
        const auto depth = static_cast<std::uint32_t>(
            (texture_page >> 7U) & 0x3U);
        if (depth == 3U) return 0U;

        // GP0(E2h): texture-window mask/offset fields operate in 8-texel units.
        const auto texture_window = environment_[1];
        const auto mask_x = texture_window & 0x1FU;
        const auto mask_y = (texture_window >> 5U) & 0x1FU;
        const auto offset_x = (texture_window >> 10U) & 0x1FU;
        const auto offset_y = (texture_window >> 15U) & 0x1FU;
        u = static_cast<std::uint8_t>(
            (static_cast<std::uint32_t>(u) & ~(mask_x << 3U)) |
            ((offset_x & mask_x) << 3U));
        v = static_cast<std::uint8_t>(
            (static_cast<std::uint32_t>(v) & ~(mask_y << 3U)) |
            ((offset_y & mask_y) << 3U));

        if (depth == 2U) {
            return vram_.read_pixel(page_x + u, page_y + v);
        }

        const auto packed_x = depth == 0U
            ? page_x + (static_cast<std::uint32_t>(u) >> 2U)
            : page_x + (static_cast<std::uint32_t>(u) >> 1U);
        const auto packed = vram_.read_pixel(packed_x, page_y + v);
        const auto index = depth == 0U
            ? static_cast<std::uint16_t>(
                (packed >> ((static_cast<std::uint32_t>(u) & 0x3U) * 4U)) & 0x0FU)
            : static_cast<std::uint16_t>(
                (packed >> ((static_cast<std::uint32_t>(u) & 0x1U) * 8U)) & 0xFFU);
        if (index == 0U) return 0U;

        const auto clut_x =
            static_cast<std::uint32_t>(clut & 0x3FU) * 16U;
        const auto clut_y =
            static_cast<std::uint32_t>((clut >> 6U) & 0x1FFU);
        return vram_.read_pixel(clut_x + index, clut_y);
    }

    [[nodiscard]] auto vram() noexcept -> GpuVram& { return vram_; }
    [[nodiscard]] auto vram() const noexcept -> const GpuVram& { return vram_; }

    [[nodiscard]] auto video_mode() const noexcept -> PsxGpuVideoMode {
        const auto horizontal_code =
            static_cast<std::uint8_t>(display_mode_ & 0x3U);
        const bool extended_368 =
            (display_mode_ & (1U << 6U)) != 0U;

        std::uint16_t horizontal_resolution = 256U;
        std::uint8_t dot_clock_divider = 10U;
        if (extended_368) {
            horizontal_resolution = 368U;
            dot_clock_divider = 7U;
        } else {
            switch (horizontal_code) {
            case 0U:
                horizontal_resolution = 256U;
                dot_clock_divider = 10U;
                break;
            case 1U:
                horizontal_resolution = 320U;
                dot_clock_divider = 8U;
                break;
            case 2U:
                horizontal_resolution = 512U;
                dot_clock_divider = 5U;
                break;
            case 3U:
                horizontal_resolution = 640U;
                dot_clock_divider = 4U;
                break;
            default:
                break;
            }
        }

        return {
            horizontal_resolution,
            dot_clock_divider,
            (display_mode_ & (1U << 3U)) != 0U,
            (display_mode_ & (1U << 5U)) != 0U,
            (display_mode_ & (1U << 2U)) != 0U,
        };
    }


    [[nodiscard]] auto drawing_environment(std::uint8_t opcode) const noexcept
        -> std::uint32_t {
        if (opcode < 0xE1U || opcode > 0xE6U) return 0U;
        return environment_[static_cast<std::size_t>(opcode - 0xE1U)];
    }

    auto reset() noexcept -> void {
        clear_command_state();
        environment_.fill(0U);
        draw_area_left_ = 0U;
        draw_area_top_ = 0U;
        draw_area_right_ = 1023U;
        draw_area_bottom_ = 511U;
        drawing_offset_x_ = 0;
        drawing_offset_y_ = 0;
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
        polyline_active_ = false;
        polyline_points_.clear();
        clear_gouraud_polyline();
        vram_to_cpu_x_ = 0U;
        vram_to_cpu_y_ = 0U;
        vram_to_cpu_width_ = 0U;
        vram_to_cpu_pixels_remaining_ = 0U;
        total_vram_to_cpu_pixels_ = 0U;
    }

    auto latch_gpu_info(std::uint32_t index) noexcept -> void {
        // Retail PS1 consoles use the v2 GPU. GP1(10h..1Fh) select an
        // internal register through the GPUREAD latch; indices mirror every
        // 16 entries on this GPU generation.
        switch (index & 0x0FU) {
        case 0x02U:
            gpuread_latch_ = environment_[1] & 0x000FFFFFU;
            gpuread_latch_valid_ = true;
            break;
        case 0x03U:
            gpuread_latch_ = environment_[2] & 0x000FFFFFU;
            gpuread_latch_valid_ = true;
            break;
        case 0x04U:
            gpuread_latch_ = environment_[3] & 0x000FFFFFU;
            gpuread_latch_valid_ = true;
            break;
        case 0x05U:
            gpuread_latch_ = environment_[4] & 0x003FFFFFU;
            gpuread_latch_valid_ = true;
            break;
        case 0x07U:
            gpuread_latch_ = 2U;
            gpuread_latch_valid_ = true;
            break;
        case 0x08U:
            gpuread_latch_ = 0U;
            gpuread_latch_valid_ = true;
            break;
        default:
            // Reserved indices preserve the previous GPUREAD value.
            break;
        }
    }

    auto acknowledge_gpu_irq() noexcept -> void {
        gpu_irq_pending_ = false;
        if (interrupts_ != nullptr) interrupts_->write_status(0xFFFDU);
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

    struct DrawPoint final {
        std::int32_t x{};
        std::int32_t y{};
    };

    struct GouraudPolylineVertex final {
        DrawPoint point{};
        std::uint32_t color{};
    };

    auto clear_gouraud_polyline() noexcept -> void {
        gouraud_polyline_active_ = false;
        gouraud_polyline_expect_vertex_ = false;
        gouraud_polyline_pending_color_ = 0U;
        gouraud_polyline_vertices_.clear();
    }

    [[nodiscard]] static auto sign_extend_11(std::uint32_t value) noexcept
        -> std::int16_t {
        value &= 0x7FFU;
        const auto signed_value = (value & 0x400U) != 0U
            ? static_cast<std::int32_t>(value) - 0x800
            : static_cast<std::int32_t>(value);
        return static_cast<std::int16_t>(signed_value);
    }

    [[nodiscard]] static auto decode_draw_point(std::uint32_t value) noexcept
        -> DrawPoint {
        return {
            static_cast<std::int32_t>(sign_extend_11(value & 0x7FFU)),
            static_cast<std::int32_t>(sign_extend_11((value >> 16U) & 0x7FFU))
        };
    }

    [[nodiscard]] static auto dither_rgb888_to_rgb555(
        std::uint32_t color, std::int32_t x, std::int32_t y,
        bool enabled) noexcept -> std::uint16_t {
        constexpr std::array<std::int8_t, 16U> matrix{
            -4,  0, -3,  1,
             2, -2,  3, -1,
            -3,  1, -4,  0,
             3, -1,  2, -2
        };
        const auto offset = enabled
            ? static_cast<std::int32_t>(
                matrix[static_cast<std::size_t>((y & 3) * 4 + (x & 3))])
            : 0;
        const auto quantize = [offset](std::uint32_t channel) noexcept {
            const auto adjusted = std::clamp(
                static_cast<std::int32_t>(channel) + offset, 0, 255);
            return static_cast<std::uint16_t>(adjusted >> 3);
        };
        const auto red = quantize(color & 0xFFU);
        const auto green = quantize((color >> 8U) & 0xFFU);
        const auto blue = quantize((color >> 16U) & 0xFFU);
        return static_cast<std::uint16_t>(
            red | (green << 5U) | (blue << 10U));
    }

    [[nodiscard]] static auto decode_rgb555(std::uint32_t word) noexcept
        -> std::uint16_t {
        const auto red = (word >> 3U) & 0x1FU;
        const auto green = (word >> 11U) & 0x1FU;
        const auto blue = (word >> 19U) & 0x1FU;
        return static_cast<std::uint16_t>(red | (green << 5U) | (blue << 10U));
    }

    [[nodiscard]] static auto decode_line_point(std::uint32_t value) noexcept
        -> DrawPoint {
        // GP0 line vertices use signed 16-bit X/Y fields.
        return {
            static_cast<std::int32_t>(static_cast<std::int16_t>(value & 0xFFFFU)),
            static_cast<std::int32_t>(static_cast<std::int16_t>(value >> 16U))
        };
    }

    [[nodiscard]] static auto blend_rgb555(
        std::uint16_t background, std::uint16_t foreground,
        std::uint32_t mode) noexcept -> std::uint16_t {
        const auto blend_channel = [mode](std::uint32_t back,
                                           std::uint32_t front) noexcept {
            switch (mode & 0x3U) {
            case 0U: return (back + front) >> 1U;
            case 1U: return std::min(31U, back + front);
            case 2U: return back > front ? back - front : 0U;
            case 3U: return std::min(31U, back + (front >> 2U));
            default: return 0U;
            }
        };
        const auto red = blend_channel(background & 0x1FU, foreground & 0x1FU);
        const auto green = blend_channel((background >> 5U) & 0x1FU,
                                         (foreground >> 5U) & 0x1FU);
        const auto blue = blend_channel((background >> 10U) & 0x1FU,
                                        (foreground >> 10U) & 0x1FU);
        return static_cast<std::uint16_t>(red | (green << 5U) | (blue << 10U));
    }

    auto draw_flat_line(DrawPoint a, DrawPoint b, std::uint32_t color,
                        bool semitransparent = false) noexcept
        -> void {
        a.x += drawing_offset_x_;
        a.y += drawing_offset_y_;
        b.x += drawing_offset_x_;
        b.y += drawing_offset_y_;

        auto x = a.x;
        auto y = a.y;
        const auto dx = std::abs(b.x - a.x);
        const auto sx = a.x < b.x ? 1 : -1;
        const auto dy = -std::abs(b.y - a.y);
        const auto sy = a.y < b.y ? 1 : -1;
        auto error = dx + dy;
        const auto mask = environment_[5] & 0x3U;

        for (;;) {
            if (x >= draw_area_left_ && x <= draw_area_right_ &&
                y >= draw_area_top_ && y <= draw_area_bottom_) {
                const auto old_pixel = vram_.read_pixel(
                    static_cast<std::uint32_t>(x),
                    static_cast<std::uint32_t>(y));
                if ((mask & 0x2U) == 0U || (old_pixel & 0x8000U) == 0U) {
                    auto pixel = dither_rgb888_to_rgb555(
                        color, x, y, (environment_[0] & (1U << 9U)) != 0U);
                    if (semitransparent)
                        pixel = blend_rgb555(old_pixel, pixel, (environment_[0] >> 5U) & 0x3U);
                    if ((mask & 0x1U) != 0U)
                        pixel = static_cast<std::uint16_t>(pixel | 0x8000U);
                    vram_.write_pixel(static_cast<std::uint32_t>(x),
                                      static_cast<std::uint32_t>(y), pixel);
                }
            }
            if (x == b.x && y == b.y) break;
            const auto twice_error = 2 * error;
            if (twice_error >= dy) {
                error += dy;
                x += sx;
            }
            if (twice_error <= dx) {
                error += dx;
                y += sy;
            }
        }
    }

    [[nodiscard]] auto execute_flat_line() noexcept -> MemoryAccess {
        const auto color = packet_[0] & 0x00FFFFFFU;
        draw_flat_line(decode_line_point(packet_[1]),
                       decode_line_point(packet_[2]), color,
                       (static_cast<std::uint8_t>(packet_[0] >> 24U) & 2U) != 0U);
        return MemoryAccess::success;
    }

    auto draw_gouraud_line(
        DrawPoint a, DrawPoint b,
        std::uint32_t color_a, std::uint32_t color_b,
        bool semitransparent = false) noexcept -> void {
        a.x += drawing_offset_x_;
        a.y += drawing_offset_y_;
        b.x += drawing_offset_x_;
        b.y += drawing_offset_y_;

        auto x = a.x;
        auto y = a.y;
        const auto dx = std::abs(b.x - a.x);
        const auto sx = a.x < b.x ? 1 : -1;
        const auto dy = -std::abs(b.y - a.y);
        const auto sy = a.y < b.y ? 1 : -1;
        auto error = dx + dy;
        const auto steps = static_cast<std::uint32_t>(
            std::max(dx, -dy));
        const auto mask = environment_[5] & 0x3U;
        std::uint32_t step = 0U;

        for (;;) {
            if (x >= draw_area_left_ && x <= draw_area_right_ &&
                y >= draw_area_top_ && y <= draw_area_bottom_) {
                const auto interpolate = [&](unsigned shift) noexcept {
                    const auto first = static_cast<std::int64_t>(
                        (color_a >> shift) & 0xFFU);
                    const auto second = static_cast<std::int64_t>(
                        (color_b >> shift) & 0xFFU);
                    if (steps == 0U) return static_cast<std::uint32_t>(first);
                    const auto remaining = static_cast<std::int64_t>(steps - step);
                    return static_cast<std::uint32_t>(
                        (first * remaining + second * step) / steps);
                };
                const auto red = interpolate(0U);
                const auto green = interpolate(8U);
                const auto blue = interpolate(16U);
                const auto old_pixel = vram_.read_pixel(
                    static_cast<std::uint32_t>(x),
                    static_cast<std::uint32_t>(y));
                if ((mask & 0x2U) == 0U || (old_pixel & 0x8000U) == 0U) {
                    auto pixel = dither_rgb888_to_rgb555(
                        red | (green << 8U) | (blue << 16U), x, y,
                        (environment_[0] & (1U << 9U)) != 0U);
                    if (semitransparent)
                        pixel = blend_rgb555(old_pixel, pixel, (environment_[0] >> 5U) & 0x3U);
                    if ((mask & 0x1U) != 0U)
                        pixel = static_cast<std::uint16_t>(pixel | 0x8000U);
                    vram_.write_pixel(static_cast<std::uint32_t>(x),
                                      static_cast<std::uint32_t>(y), pixel);
                }
            }
            if (x == b.x && y == b.y) break;
            const auto twice_error = 2 * error;
            if (twice_error >= dy) {
                error += dy;
                x += sx;
            }
            if (twice_error <= dx) {
                error += dx;
                y += sy;
            }
            ++step;
        }
    }

    [[nodiscard]] auto execute_gouraud_line() noexcept -> MemoryAccess {
        draw_gouraud_line(
            decode_line_point(packet_[1]),
            decode_line_point(packet_[3]),
            packet_[0] & 0x00FFFFFFU,
            packet_[2] & 0x00FFFFFFU,
            (static_cast<std::uint8_t>(packet_[0] >> 24U) & 2U) != 0U);
        return MemoryAccess::success;
    }

    auto draw_flat_triangle(
        DrawPoint a, DrawPoint b, DrawPoint c,
        std::uint16_t color, bool semitransparent = false) noexcept -> void {
        a.x += drawing_offset_x_;
        a.y += drawing_offset_y_;
        b.x += drawing_offset_x_;
        b.y += drawing_offset_y_;
        c.x += drawing_offset_x_;
        c.y += drawing_offset_y_;

        const auto edge = [](const DrawPoint& p0, const DrawPoint& p1,
                             std::int64_t px, std::int64_t py) noexcept {
            return (static_cast<std::int64_t>(p1.x) - p0.x) *
                       (py - static_cast<std::int64_t>(p0.y) * 2) -
                   (static_cast<std::int64_t>(p1.y) - p0.y) *
                       (px - static_cast<std::int64_t>(p0.x) * 2);
        };

        auto area = edge(a, b, static_cast<std::int64_t>(c.x) * 2,
                         static_cast<std::int64_t>(c.y) * 2);
        if (area == 0) return;
        if (area < 0) {
            std::swap(b, c);
            area = -area;
        }

        const auto min_x = std::max<std::int32_t>(
            std::min({a.x, b.x, c.x}), draw_area_left_);
        const auto max_x = std::min<std::int32_t>(
            std::max({a.x, b.x, c.x}), draw_area_right_);
        const auto min_y = std::max<std::int32_t>(
            std::min({a.y, b.y, c.y}), draw_area_top_);
        const auto max_y = std::min<std::int32_t>(
            std::max({a.y, b.y, c.y}), draw_area_bottom_);
        if (min_x > max_x || min_y > max_y) return;

        const auto mask = environment_[5] & 0x3U;
        for (auto y = min_y; y <= max_y; ++y) {
            for (auto x = min_x; x <= max_x; ++x) {
                const auto px = static_cast<std::int64_t>(x) * 2 + 1;
                const auto py = static_cast<std::int64_t>(y) * 2 + 1;
                const auto e0 = edge(a, b, px, py);
                const auto e1 = edge(b, c, px, py);
                const auto e2 = edge(c, a, px, py);
                if (e0 < 0 || e1 < 0 || e2 < 0) continue;
                const auto old_pixel = vram_.read_pixel(
                    static_cast<std::uint32_t>(x),
                    static_cast<std::uint32_t>(y));
                if ((mask & 0x2U) != 0U && (old_pixel & 0x8000U) != 0U)
                    continue;
                auto pixel = semitransparent
                    ? blend_rgb555(old_pixel, color, (environment_[0] >> 5U) & 0x3U)
                    : color;
                if ((mask & 0x1U) != 0U)
                    pixel = static_cast<std::uint16_t>(pixel | 0x8000U);
                vram_.write_pixel(static_cast<std::uint32_t>(x),
                                  static_cast<std::uint32_t>(y), pixel);
            }
        }
    }

    auto draw_gouraud_triangle(
        DrawPoint a, DrawPoint b, DrawPoint c,
        std::array<std::uint32_t, 3U> colors,
        bool semitransparent = false) noexcept -> void {
        a.x += drawing_offset_x_;
        a.y += drawing_offset_y_;
        b.x += drawing_offset_x_;
        b.y += drawing_offset_y_;
        c.x += drawing_offset_x_;
        c.y += drawing_offset_y_;

        const auto edge = [](const DrawPoint& p0, const DrawPoint& p1,
                             std::int64_t px, std::int64_t py) noexcept {
            return (static_cast<std::int64_t>(p1.x) - p0.x) *
                       (py - static_cast<std::int64_t>(p0.y) * 2) -
                   (static_cast<std::int64_t>(p1.y) - p0.y) *
                       (px - static_cast<std::int64_t>(p0.x) * 2);
        };

        auto area = edge(a, b, static_cast<std::int64_t>(c.x) * 2,
                         static_cast<std::int64_t>(c.y) * 2);
        if (area == 0) return;
        if (area < 0) {
            std::swap(b, c);
            std::swap(colors[1], colors[2]);
            area = -area;
        }

        const auto min_x = std::max<std::int32_t>(
            std::min({a.x, b.x, c.x}), draw_area_left_);
        const auto max_x = std::min<std::int32_t>(
            std::max({a.x, b.x, c.x}), draw_area_right_);
        const auto min_y = std::max<std::int32_t>(
            std::min({a.y, b.y, c.y}), draw_area_top_);
        const auto max_y = std::min<std::int32_t>(
            std::max({a.y, b.y, c.y}), draw_area_bottom_);
        if (min_x > max_x || min_y > max_y) return;

        const auto mask = environment_[5] & 0x3U;
        for (auto y = min_y; y <= max_y; ++y) {
            for (auto x = min_x; x <= max_x; ++x) {
                const auto px = static_cast<std::int64_t>(x) * 2 + 1;
                const auto py = static_cast<std::int64_t>(y) * 2 + 1;
                const auto w0 = edge(b, c, px, py);
                const auto w1 = edge(c, a, px, py);
                const auto w2 = edge(a, b, px, py);
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;

                const auto old_pixel = vram_.read_pixel(
                    static_cast<std::uint32_t>(x),
                    static_cast<std::uint32_t>(y));
                if ((mask & 0x2U) != 0U && (old_pixel & 0x8000U) != 0U)
                    continue;

                const auto interpolate = [&](unsigned shift) noexcept {
                    const auto c0 = static_cast<std::int64_t>(
                        (colors[0] >> shift) & 0xFFU);
                    const auto c1 = static_cast<std::int64_t>(
                        (colors[1] >> shift) & 0xFFU);
                    const auto c2 = static_cast<std::int64_t>(
                        (colors[2] >> shift) & 0xFFU);
                    return static_cast<std::uint32_t>(
                        (w0 * c0 + w1 * c1 + w2 * c2) / area);
                };
                const auto red = interpolate(0U);
                const auto green = interpolate(8U);
                const auto blue = interpolate(16U);
                auto pixel = dither_rgb888_to_rgb555(
                    red | (green << 8U) | (blue << 16U), x, y,
                    (environment_[0] & (1U << 9U)) != 0U);
                if (semitransparent)
                    pixel = blend_rgb555(old_pixel, pixel, (environment_[0] >> 5U) & 0x3U);
                if ((mask & 0x1U) != 0U)
                    pixel = static_cast<std::uint16_t>(pixel | 0x8000U);
                vram_.write_pixel(static_cast<std::uint32_t>(x),
                                  static_cast<std::uint32_t>(y), pixel);
            }
        }
    }

    auto draw_textured_triangle(
        DrawPoint a, DrawPoint b, DrawPoint c,
        std::array<std::uint16_t, 3U> u,
        std::array<std::uint16_t, 3U> v,
        std::uint16_t clut, std::uint16_t texture_page,
        std::uint32_t modulation_color, bool raw_texture,
        bool semitransparent,
        std::array<std::uint32_t, 3U> vertex_colors = {},
        bool gouraud_modulation = false) noexcept -> void {
        a.x += drawing_offset_x_; a.y += drawing_offset_y_;
        b.x += drawing_offset_x_; b.y += drawing_offset_y_;
        c.x += drawing_offset_x_; c.y += drawing_offset_y_;
        const auto edge = [](const DrawPoint& p0, const DrawPoint& p1,
                             std::int64_t px, std::int64_t py) noexcept {
            return (static_cast<std::int64_t>(p1.x) - p0.x) *
                       (py - static_cast<std::int64_t>(p0.y) * 2) -
                   (static_cast<std::int64_t>(p1.y) - p0.y) *
                       (px - static_cast<std::int64_t>(p0.x) * 2);
        };
        auto area = edge(a, b, static_cast<std::int64_t>(c.x) * 2,
                         static_cast<std::int64_t>(c.y) * 2);
        if (area == 0) return;
        if (area < 0) {
            std::swap(b, c); std::swap(u[1], u[2]); std::swap(v[1], v[2]);
            area = -area;
        }
        const auto min_x = std::max<std::int32_t>(
            std::min({a.x, b.x, c.x}), draw_area_left_);
        const auto max_x = std::min<std::int32_t>(
            std::max({a.x, b.x, c.x}), draw_area_right_);
        const auto min_y = std::max<std::int32_t>(
            std::min({a.y, b.y, c.y}), draw_area_top_);
        const auto max_y = std::min<std::int32_t>(
            std::max({a.y, b.y, c.y}), draw_area_bottom_);
        if (min_x > max_x || min_y > max_y) return;
        const auto mask = environment_[5] & 0x3U;
        const auto interpolate = [area](
            std::int64_t w0, std::int64_t w1, std::int64_t w2,
            const std::array<std::uint16_t, 3U>& values) noexcept {
            const auto result = w0 * values[0] + w1 * values[1] + w2 * values[2];
            return static_cast<std::uint8_t>(
                std::clamp<std::int64_t>(result / area, 0, 255));
        };
        for (auto y = min_y; y <= max_y; ++y) {
            for (auto x = min_x; x <= max_x; ++x) {
                const auto px = static_cast<std::int64_t>(x) * 2 + 1;
                const auto py = static_cast<std::int64_t>(y) * 2 + 1;
                const auto w0 = edge(b, c, px, py);
                const auto w1 = edge(c, a, px, py);
                const auto w2 = edge(a, b, px, py);
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                const auto old_pixel = vram_.read_pixel(
                    static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));
                if ((mask & 0x2U) != 0U && (old_pixel & 0x8000U) != 0U)
                    continue;
                const auto texel = sample_texture(
                    texture_page, clut,
                    interpolate(w0, w1, w2, u), interpolate(w0, w1, w2, v));
                if (texel == 0U) continue;
                std::uint16_t pixel = texel;
                if (!raw_texture) {
                    auto modulation = modulation_color;
                    if (gouraud_modulation) {
                        const auto interpolate_color = [&](unsigned shift) noexcept {
                            const auto c0 = static_cast<std::int64_t>(
                                (vertex_colors[0] >> shift) & 0xFFU);
                            const auto c1 = static_cast<std::int64_t>(
                                (vertex_colors[1] >> shift) & 0xFFU);
                            const auto c2 = static_cast<std::int64_t>(
                                (vertex_colors[2] >> shift) & 0xFFU);
                            return static_cast<std::uint32_t>(
                                (w0 * c0 + w1 * c1 + w2 * c2) / area);
                        };
                        modulation = interpolate_color(0U) |
                            (interpolate_color(8U) << 8U) |
                            (interpolate_color(16U) << 16U);
                    }
                    const auto channel = [modulation, texel](
                        unsigned texture_shift, unsigned color_shift) noexcept {
                        const auto t = static_cast<std::uint32_t>(
                            (texel >> texture_shift) & 0x1FU) * 8U;
                        const auto color_channel = (modulation >> color_shift) & 0xFFU;
                        return std::min(255U, (t * color_channel) >> 7U);
                    };
                    const auto red = channel(0U, 0U);
                    const auto green = channel(5U, 8U);
                    const auto blue = channel(10U, 16U);
                    pixel = dither_rgb888_to_rgb555(
                        red | (green << 8U) | (blue << 16U), x, y,
                        (environment_[0] & (1U << 9U)) != 0U);
                }
                if (semitransparent && (texel & 0x8000U) != 0U)
                    pixel = blend_rgb555(old_pixel, pixel, (environment_[0] >> 5U) & 0x3U);
                if ((texel & 0x8000U) != 0U || (mask & 0x1U) != 0U)
                    pixel = static_cast<std::uint16_t>(pixel | 0x8000U);
                vram_.write_pixel(static_cast<std::uint32_t>(x),
                                  static_cast<std::uint32_t>(y), pixel);
            }
        }
    }

    [[nodiscard]] auto execute_textured_polygon() noexcept -> MemoryAccess {
        const auto opcode = static_cast<std::uint8_t>(packet_[0] >> 24U);
        if (!((opcode >= 0x24U && opcode <= 0x27U) ||
              (opcode >= 0x2CU && opcode <= 0x2FU)))
            return MemoryAccess::unmapped;
        const auto a = decode_draw_point(packet_[1]);
        const auto b = decode_draw_point(packet_[3]);
        const auto c = decode_draw_point(packet_[5]);
        const std::array<std::uint16_t, 3U> u{
            static_cast<std::uint16_t>(packet_[2] & 0xFFU),
            static_cast<std::uint16_t>(packet_[4] & 0xFFU),
            static_cast<std::uint16_t>(packet_[6] & 0xFFU)};
        const std::array<std::uint16_t, 3U> v{
            static_cast<std::uint16_t>((packet_[2] >> 8U) & 0xFFU),
            static_cast<std::uint16_t>((packet_[4] >> 8U) & 0xFFU),
            static_cast<std::uint16_t>((packet_[6] >> 8U) & 0xFFU)};
        const auto clut = static_cast<std::uint16_t>(packet_[2] >> 16U);
        const auto texture_page = static_cast<std::uint16_t>(
            (packet_[4] >> 16U) & 0x1FFU);
        const auto modulation = packet_[0] & 0x00FFFFFFU;
        const bool raw_texture = (opcode & 0x02U) != 0U;
        draw_textured_triangle(a, b, c, u, v, clut, texture_page,
                               modulation, raw_texture, (opcode & 1U) != 0U);
        if (opcode == 0x2CU || opcode == 0x2DU || opcode == 0x2EU || opcode == 0x2FU) {
            const auto d = decode_draw_point(packet_[7]);
            const std::array<std::uint16_t, 3U> second_u{
                u[1], u[2], static_cast<std::uint16_t>(packet_[8] & 0xFFU)};
            const std::array<std::uint16_t, 3U> second_v{
                v[1], v[2], static_cast<std::uint16_t>(
                    (packet_[8] >> 8U) & 0xFFU)};
            draw_textured_triangle(b, c, d, second_u, second_v, clut,
                                   texture_page, modulation, raw_texture, (opcode & 1U) != 0U);
        }
        return MemoryAccess::success;
    }

    [[nodiscard]] auto execute_gouraud_textured_polygon() noexcept -> MemoryAccess {
        const auto opcode = static_cast<std::uint8_t>(packet_[0] >> 24U);
        const bool triangle = opcode >= 0x34U && opcode <= 0x37U;
        const bool quad = opcode >= 0x3CU && opcode <= 0x3FU;
        if (!triangle && !quad) return MemoryAccess::unmapped;

        const auto a = decode_draw_point(packet_[1]);
        const auto b = decode_draw_point(packet_[4]);
        const auto c = decode_draw_point(packet_[7]);
        const std::array<std::uint16_t, 3U> u{
            static_cast<std::uint16_t>(packet_[2] & 0xFFU),
            static_cast<std::uint16_t>(packet_[5] & 0xFFU),
            static_cast<std::uint16_t>(packet_[8] & 0xFFU)};
        const std::array<std::uint16_t, 3U> v{
            static_cast<std::uint16_t>((packet_[2] >> 8U) & 0xFFU),
            static_cast<std::uint16_t>((packet_[5] >> 8U) & 0xFFU),
            static_cast<std::uint16_t>((packet_[8] >> 8U) & 0xFFU)};
        const std::array<std::uint32_t, 3U> colors{
            packet_[0] & 0x00FFFFFFU,
            packet_[3] & 0x00FFFFFFU,
            packet_[6] & 0x00FFFFFFU};
        const auto clut = static_cast<std::uint16_t>(packet_[2] >> 16U);
        const auto texture_page = static_cast<std::uint16_t>(
            (packet_[5] >> 16U) & 0x1FFU);
        const bool raw_texture = (opcode & 0x02U) != 0U;
        const bool semitransparent = (opcode & 0x01U) != 0U;
        draw_textured_triangle(a, b, c, u, v, clut, texture_page,
                               0x00808080U, raw_texture, semitransparent,
                               colors, true);

        if (quad) {
            const auto d = decode_draw_point(packet_[10]);
            const std::array<std::uint16_t, 3U> second_u{
                u[1], u[2], static_cast<std::uint16_t>(packet_[11] & 0xFFU)};
            const std::array<std::uint16_t, 3U> second_v{
                v[1], v[2], static_cast<std::uint16_t>(
                    (packet_[11] >> 8U) & 0xFFU)};
            const std::array<std::uint32_t, 3U> second_colors{
                colors[1], colors[2], packet_[9] & 0x00FFFFFFU};
            draw_textured_triangle(b, c, d, second_u, second_v, clut,
                texture_page, 0x00808080U, raw_texture, semitransparent,
                second_colors, true);
        }
        return MemoryAccess::success;
    }

    [[nodiscard]] auto execute_gouraud_polygon() noexcept -> MemoryAccess {
        const auto opcode = static_cast<std::uint8_t>(packet_[0] >> 24U);
        if (opcode != 0x30U && opcode != 0x32U &&
            opcode != 0x38U && opcode != 0x3AU)
            return MemoryAccess::unmapped;

        const auto a = decode_draw_point(packet_[1]);
        const auto b = decode_draw_point(packet_[3]);
        const auto c = decode_draw_point(packet_[5]);
        const std::array<std::uint32_t, 3U> colors{
            packet_[0] & 0x00FFFFFFU,
            packet_[2] & 0x00FFFFFFU,
            packet_[4] & 0x00FFFFFFU
        };
        const bool semitransparent = (opcode & 2U) != 0U;
        draw_gouraud_triangle(a, b, c, colors, semitransparent);

        if (opcode == 0x38U || opcode == 0x3AU) {
            const auto d = decode_draw_point(packet_[7]);
            const std::array<std::uint32_t, 3U> second_colors{
                packet_[2] & 0x00FFFFFFU,
                packet_[4] & 0x00FFFFFFU,
                packet_[6] & 0x00FFFFFFU
            };
            draw_gouraud_triangle(b, c, d, second_colors, semitransparent);
        }
        return MemoryAccess::success;
    }

    [[nodiscard]] auto execute_flat_polygon() noexcept -> MemoryAccess {
        const auto opcode = static_cast<std::uint8_t>(packet_[0] >> 24U);
        if ((opcode >= 0x24U && opcode <= 0x27U) ||
            (opcode >= 0x2CU && opcode <= 0x2FU))
            return execute_textured_polygon();
        if ((opcode & 0x14U) != 0U) return MemoryAccess::unmapped;
        const auto red = (packet_[0] >> 3U) & 0x1FU;
        const auto green = (packet_[0] >> 11U) & 0x1FU;
        const auto blue = (packet_[0] >> 19U) & 0x1FU;
        const auto color = static_cast<std::uint16_t>(
            red | (green << 5U) | (blue << 10U));
        const auto a = decode_draw_point(packet_[1]);
        const auto b = decode_draw_point(packet_[2]);
        const auto c = decode_draw_point(packet_[3]);
        const bool semitransparent = (opcode & 0x02U) != 0U;
        draw_flat_triangle(a, b, c, color, semitransparent);
        if ((opcode & 0x08U) != 0U) {
            const auto d = decode_draw_point(packet_[4]);
            draw_flat_triangle(b, c, d, color, semitransparent);
        }
        return MemoryAccess::success;
    }

    [[nodiscard]] auto execute_textured_rectangle() noexcept -> MemoryAccess {
        const auto opcode = static_cast<std::uint8_t>(packet_[0] >> 24U);
        const auto position = decode_draw_point(packet_[1]);
        const auto uv = packet_[2];
        const auto u0 = static_cast<std::uint8_t>(uv & 0xFFU);
        const auto v0 = static_cast<std::uint8_t>((uv >> 8U) & 0xFFU);
        const auto clut = static_cast<std::uint16_t>(uv >> 16U);
        std::uint32_t width = 0U;
        std::uint32_t height = 0U;
        const auto rectangle_mode = static_cast<std::uint8_t>(opcode & 0xFCU);
        if (rectangle_mode == 0x64U) {
            width = packet_[3] & 0x3FFU;
            height = (packet_[3] >> 16U) & 0x1FFU;
        } else if (rectangle_mode == 0x6CU) {
            width = 1U; height = 1U;
        } else if (rectangle_mode == 0x74U) {
            width = 8U; height = 8U;
        } else if (rectangle_mode == 0x7CU) {
            width = 16U; height = 16U;
        } else {
            return MemoryAccess::unmapped;
        }
        if (width == 0U || height == 0U) return MemoryAccess::success;

        const auto left = std::max<std::int32_t>(
            position.x + drawing_offset_x_, draw_area_left_);
        const auto top = std::max<std::int32_t>(
            position.y + drawing_offset_y_, draw_area_top_);
        const auto right = std::min<std::int32_t>(
            position.x + drawing_offset_x_ + static_cast<std::int32_t>(width) - 1,
            draw_area_right_);
        const auto bottom = std::min<std::int32_t>(
            position.y + drawing_offset_y_ + static_cast<std::int32_t>(height) - 1,
            draw_area_bottom_);
        if (left > right || top > bottom) return MemoryAccess::success;

        const auto texture_page = static_cast<std::uint16_t>(environment_[0] & 0x1FFU);
        const auto color = packet_[0] & 0x00FFFFFFU;
        const bool raw_texture = (opcode & 0x02U) != 0U;
        const bool semitransparent = (opcode & 0x01U) != 0U;
        const auto mask = environment_[5] & 0x3U;
        for (auto y = top; y <= bottom; ++y) {
            for (auto x = left; x <= right; ++x) {
                const auto u = static_cast<std::uint8_t>(
                    static_cast<std::uint32_t>(u0) +
                    static_cast<std::uint32_t>(x - (position.x + drawing_offset_x_)));
                const auto v = static_cast<std::uint8_t>(
                    static_cast<std::uint32_t>(v0) +
                    static_cast<std::uint32_t>(y - (position.y + drawing_offset_y_)));
                const auto texel = sample_texture(texture_page, clut, u, v);
                if (texel == 0U) continue;

                const auto old_pixel = vram_.read_pixel(
                    static_cast<std::uint32_t>(x),
                    static_cast<std::uint32_t>(y));
                if ((mask & 0x2U) != 0U && (old_pixel & 0x8000U) != 0U)
                    continue;

                auto pixel = texel;
                if (!raw_texture) {
                    const auto modulate = [&](unsigned shift) noexcept {
                        const auto texel_channel = static_cast<std::uint32_t>(
                            (texel >> shift) & 0x1FU) * 8U;
                        const auto vertex_channel = (color >> (shift == 0U ? 0U :
                            (shift == 5U ? 8U : 16U))) & 0xFFU;
                        return std::min(255U, (texel_channel * vertex_channel) >> 7U);
                    };
                    const auto red = modulate(0U);
                    const auto green = modulate(5U);
                    const auto blue = modulate(10U);
                    pixel = dither_rgb888_to_rgb555(
                        red | (green << 8U) | (blue << 16U), x, y,
                        (environment_[0] & (1U << 9U)) != 0U);
                }
                if (semitransparent && (texel & 0x8000U) != 0U)
                    pixel = blend_rgb555(old_pixel, pixel, (environment_[0] >> 5U) & 0x3U);
                if ((texel & 0x8000U) != 0U || (mask & 0x1U) != 0U)
                    pixel = static_cast<std::uint16_t>(pixel | 0x8000U);
                vram_.write_pixel(static_cast<std::uint32_t>(x),
                                  static_cast<std::uint32_t>(y), pixel);
            }
        }
        return MemoryAccess::success;
    }

    [[nodiscard]] auto execute_flat_rectangle() noexcept -> MemoryAccess {
        const auto opcode = static_cast<std::uint8_t>(packet_[0] >> 24U);
        if ((opcode >= 0x64U && opcode <= 0x67U) ||
            (opcode >= 0x6CU && opcode <= 0x6FU) ||
            (opcode >= 0x74U && opcode <= 0x77U) ||
            (opcode >= 0x7CU && opcode <= 0x7FU))
            return execute_textured_rectangle();
        if ((opcode & 0x04U) != 0U) return MemoryAccess::unmapped;
        const auto red = (packet_[0] >> 3U) & 0x1FU;
        const auto green = (packet_[0] >> 11U) & 0x1FU;
        const auto blue = (packet_[0] >> 19U) & 0x1FU;
        const auto color = static_cast<std::uint16_t>(
            red | (green << 5U) | (blue << 10U));
        auto position = decode_draw_point(packet_[1]);
        position.x += drawing_offset_x_;
        position.y += drawing_offset_y_;

        std::uint32_t width = 0U;
        std::uint32_t height = 0U;
        switch ((opcode >> 3U) & 0x3U) {
        case 0U:
            width = packet_[2] & 0x3FFU;
            height = (packet_[2] >> 16U) & 0x1FFU;
            break;
        case 1U: width = 1U; height = 1U; break;
        case 2U: width = 8U; height = 8U; break;
        case 3U: width = 16U; height = 16U; break;
        default: return MemoryAccess::unmapped;
        }
        if (width == 0U || height == 0U) return MemoryAccess::success;

        const auto left = std::max<std::int32_t>(position.x, draw_area_left_);
        const auto top = std::max<std::int32_t>(position.y, draw_area_top_);
        const auto right = std::min<std::int32_t>(
            position.x + static_cast<std::int32_t>(width) - 1,
            draw_area_right_);
        const auto bottom = std::min<std::int32_t>(
            position.y + static_cast<std::int32_t>(height) - 1,
            draw_area_bottom_);
        if (left > right || top > bottom) return MemoryAccess::success;

        const auto mask = environment_[5] & 0x3U;
        for (auto y = top; y <= bottom; ++y) {
            for (auto x = left; x <= right; ++x) {
                const auto old_pixel = vram_.read_pixel(
                    static_cast<std::uint32_t>(x),
                    static_cast<std::uint32_t>(y));
                if ((mask & 0x2U) != 0U && (old_pixel & 0x8000U) != 0U)
                    continue;
                auto pixel = (opcode & 0x02U) != 0U
                    ? blend_rgb555(old_pixel, color, (environment_[0] >> 5U) & 0x3U)
                    : color;
                if ((mask & 0x1U) != 0U)
                    pixel = static_cast<std::uint16_t>(pixel | 0x8000U);
                vram_.write_pixel(static_cast<std::uint32_t>(x),
                                  static_cast<std::uint32_t>(y), pixel);
            }
        }
        return MemoryAccess::success;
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
    std::array<std::uint32_t, 12U> packet_{};
    std::array<std::uint32_t, 6U> environment_{};
    std::vector<DrawPoint> polyline_points_{};
    std::vector<GouraudPolylineVertex> gouraud_polyline_vertices_{};
    std::uint32_t polyline_color_{};
    std::uint32_t gouraud_polyline_pending_color_{};
    bool polyline_semitransparent_{};
    bool gouraud_polyline_semitransparent_{};
    bool polyline_active_{};
    bool gouraud_polyline_active_{};
    bool gouraud_polyline_expect_vertex_{};
    std::uint8_t packet_size_{};
    std::uint8_t packet_expected_{};
    bool cpu_to_vram_active_{};
    std::uint32_t cpu_to_vram_x_{};
    std::uint32_t cpu_to_vram_y_{};
    std::uint32_t cpu_to_vram_width_{};
    std::uint32_t cpu_to_vram_pixels_remaining_{};
    std::uint32_t total_cpu_to_vram_pixels_{};
    bool vram_to_cpu_active_{};
    std::uint32_t gpuread_latch_{};
    bool gpuread_latch_valid_{};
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
    std::uint16_t draw_area_left_{};
    std::uint16_t draw_area_top_{};
    std::uint16_t draw_area_right_{1023U};
    std::uint16_t draw_area_bottom_{511U};
    std::int16_t drawing_offset_x_{};
    std::int16_t drawing_offset_y_{};
};

} // namespace nemesis::mips
