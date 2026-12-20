#include <nemesis/mips/psx_gpu.hpp>
#include <nemesis/mips/psx_bus.hpp>

#include <cstdint>
#include <iostream>

auto test_psx_gpu() -> bool {
    using nemesis::mips::MemoryAccess;
    using nemesis::mips::PsxBus;
    using nemesis::mips::PsxGpu;
    const auto fail = [](int line) noexcept {
        std::cerr << "PS1 GPU test failed at line " << line << "\\n";
        return false;
    };

    // GP0 semitransparency: all four E1 blend modes, RGB555 channel arithmetic.
    constexpr std::array<std::uint16_t, 4U> expected_blends{
        0x3C0FU, // Average: (blue + red) / 2.
        0x7C1FU, // Add: saturate each channel at 31.
        0x7C00U, // Subtract: background minus foreground, clamp at zero.
        0x7C07U  // Add quarter: background plus foreground / 4.
    };
    for (std::uint32_t mode = 0U; mode < expected_blends.size(); ++mode) {
        PsxGpu blend_gpu{};
        blend_gpu.vram().write_pixel(0U, 0U, 0x7C00U); // Blue destination.
        const auto blend_env = blend_gpu.write_gp0(0xE1000000U | (mode << 5U));
        const auto blend_command = blend_gpu.write_gp0(0x6A0000F8U);
        const auto blend_position = blend_gpu.write_gp0(0U);
        const auto blend_pixel = blend_gpu.vram().read_pixel(0U, 0U);
        if (blend_env != MemoryAccess::success ||
            blend_command != MemoryAccess::success ||
            blend_position != MemoryAccess::success ||
            blend_pixel != expected_blends[mode]) {
            std::cerr << "PS1 blend mode " << mode << " failed: pixel="
                      << blend_pixel << " expected=" << expected_blends[mode]
                      << "\\n";
            return fail(__LINE__);
        }
    }

    // Semitransparent flat and Gouraud line/triangle command variants.
    PsxGpu semi_line_gpu{};
    semi_line_gpu.vram().write_pixel(0U, 0U, 0x7C00U);
    semi_line_gpu.vram().write_pixel(1U, 0U, 0x7C00U);
    semi_line_gpu.vram().write_pixel(2U, 0U, 0x7C00U);
    const auto semi_line_command = semi_line_gpu.write_gp0(0x420000F8U);
    const auto semi_line_start = semi_line_gpu.write_gp0(0U);
    const auto semi_line_end = semi_line_gpu.write_gp0(2U);
    const auto semi_line_pixel = semi_line_gpu.vram().read_pixel(1U, 0U);
    if (semi_line_command != MemoryAccess::success ||
        semi_line_start != MemoryAccess::success ||
        semi_line_end != MemoryAccess::success ||
        semi_line_pixel != 0x3C0FU) {
        std::cerr << "Semitransparent flat line failed: "
                  << static_cast<int>(semi_line_command) << ", "
                  << static_cast<int>(semi_line_start) << ", "
                  << static_cast<int>(semi_line_end) << ", pixel="
                  << semi_line_pixel << "\\n";
        return fail(__LINE__);
    }

    PsxGpu semi_polyline_gpu{};
    semi_polyline_gpu.vram().write_pixel(10U, 10U, 0x7C00U);
    semi_polyline_gpu.vram().write_pixel(11U, 10U, 0x7C00U);
    semi_polyline_gpu.vram().write_pixel(12U, 10U, 0x7C00U);
    if (semi_polyline_gpu.write_gp0(0x4A0000F8U) != MemoryAccess::success ||
        semi_polyline_gpu.write_gp0((10U << 16U) | 10U) != MemoryAccess::success ||
        semi_polyline_gpu.write_gp0((10U << 16U) | 12U) != MemoryAccess::success ||
        semi_polyline_gpu.write_gp0(0x50005000U) != MemoryAccess::success ||
        semi_polyline_gpu.vram().read_pixel(11U, 10U) != 0x3C0FU) {
        std::cerr << "Semitransparent flat polyline failed\\n";
        return fail(__LINE__);
    }

    PsxGpu semi_gouraud_line_gpu{};
    semi_gouraud_line_gpu.vram().write_pixel(20U, 20U, 0x7C00U);
    semi_gouraud_line_gpu.vram().write_pixel(21U, 20U, 0x7C00U);
    semi_gouraud_line_gpu.vram().write_pixel(22U, 20U, 0x7C00U);
    if (semi_gouraud_line_gpu.write_gp0(0x520000F8U) != MemoryAccess::success ||
        semi_gouraud_line_gpu.write_gp0((20U << 16U) | 20U) != MemoryAccess::success ||
        semi_gouraud_line_gpu.write_gp0(0x000000F8U) != MemoryAccess::success ||
        semi_gouraud_line_gpu.write_gp0((20U << 16U) | 22U) != MemoryAccess::success ||
        semi_gouraud_line_gpu.vram().read_pixel(21U, 20U) != 0x3C0FU) {
        std::cerr << "Semitransparent Gouraud line failed\\n";
        return fail(__LINE__);
    }

    PsxGpu semi_gouraud_triangle_gpu{};
    semi_gouraud_triangle_gpu.vram().write_pixel(31U, 31U, 0x7C00U);
    if (semi_gouraud_triangle_gpu.write_gp0(0x320000F8U) != MemoryAccess::success ||
        semi_gouraud_triangle_gpu.write_gp0((30U << 16U) | 30U) != MemoryAccess::success ||
        semi_gouraud_triangle_gpu.write_gp0(0x000000F8U) != MemoryAccess::success ||
        semi_gouraud_triangle_gpu.write_gp0((30U << 16U) | 34U) != MemoryAccess::success ||
        semi_gouraud_triangle_gpu.write_gp0(0x000000F8U) != MemoryAccess::success ||
        semi_gouraud_triangle_gpu.write_gp0((34U << 16U) | 30U) != MemoryAccess::success ||
        semi_gouraud_triangle_gpu.vram().read_pixel(31U, 31U) != 0x3C0FU) {
        std::cerr << "Semitransparent Gouraud triangle failed\\n";
        return fail(__LINE__);
    }

    PsxGpu semi_flat_triangle_gpu{};
    semi_flat_triangle_gpu.vram().write_pixel(51U, 51U, 0x7C00U);
    if (semi_flat_triangle_gpu.write_gp0(0x220000F8U) != MemoryAccess::success ||
        semi_flat_triangle_gpu.write_gp0((50U << 16U) | 50U) != MemoryAccess::success ||
        semi_flat_triangle_gpu.write_gp0((50U << 16U) | 54U) != MemoryAccess::success ||
        semi_flat_triangle_gpu.write_gp0((54U << 16U) | 50U) != MemoryAccess::success ||
        semi_flat_triangle_gpu.vram().read_pixel(51U, 51U) != 0x3C0FU) {
        std::cerr << "Semitransparent flat triangle failed\\n";
        return fail(__LINE__);
    }

    PsxGpu semi_gouraud_polyline_gpu{};
    semi_gouraud_polyline_gpu.vram().write_pixel(40U, 40U, 0x7C00U);
    semi_gouraud_polyline_gpu.vram().write_pixel(41U, 40U, 0x7C00U);
    semi_gouraud_polyline_gpu.vram().write_pixel(42U, 40U, 0x7C00U);
    if (semi_gouraud_polyline_gpu.write_gp0(0x5A0000F8U) != MemoryAccess::success ||
        semi_gouraud_polyline_gpu.write_gp0((40U << 16U) | 40U) != MemoryAccess::success ||
        semi_gouraud_polyline_gpu.write_gp0(0x000000F8U) != MemoryAccess::success ||
        semi_gouraud_polyline_gpu.write_gp0((40U << 16U) | 42U) != MemoryAccess::success ||
        semi_gouraud_polyline_gpu.write_gp0(0x50005000U) != MemoryAccess::success ||
        semi_gouraud_polyline_gpu.vram().read_pixel(41U, 40U) != 0x3C0FU) {
        std::cerr << "Semitransparent Gouraud polyline failed\\n";
        return fail(__LINE__);
    }

    // Textured semi-transparency is gated by the source texel STP bit.
    PsxGpu stp_rectangle_gpu{};
    stp_rectangle_gpu.vram().write_pixel(5U, 5U, 0x801FU); // STP + red.
    stp_rectangle_gpu.vram().write_pixel(0U, 0U, 0x7C00U); // Blue destination.
    if (stp_rectangle_gpu.write_gp0(0xE1000100U) != MemoryAccess::success ||
        stp_rectangle_gpu.write_gp0(0x6F000000U) != MemoryAccess::success ||
        stp_rectangle_gpu.write_gp0(0U) != MemoryAccess::success ||
        stp_rectangle_gpu.write_gp0((5U << 8U) | 5U) != MemoryAccess::success ||
        stp_rectangle_gpu.vram().read_pixel(0U, 0U) != 0xBC0FU) {
        std::cerr << "Textured rectangle STP blend failed: "
                  << stp_rectangle_gpu.vram().read_pixel(0U, 0U) << "\\n";
        return fail(__LINE__);
    }

    PsxGpu no_stp_rectangle_gpu{};
    no_stp_rectangle_gpu.vram().write_pixel(5U, 5U, 0x001FU); // Red, STP clear.
    no_stp_rectangle_gpu.vram().write_pixel(0U, 0U, 0x7C00U);
    if (no_stp_rectangle_gpu.write_gp0(0xE1000100U) != MemoryAccess::success ||
        no_stp_rectangle_gpu.write_gp0(0x6F000000U) != MemoryAccess::success ||
        no_stp_rectangle_gpu.write_gp0(0U) != MemoryAccess::success ||
        no_stp_rectangle_gpu.write_gp0((5U << 8U) | 5U) != MemoryAccess::success ||
        no_stp_rectangle_gpu.vram().read_pixel(0U, 0U) != 0x001FU) {
        std::cerr << "Textured rectangle STP-clear opaque path failed: "
                  << no_stp_rectangle_gpu.vram().read_pixel(0U, 0U) << "\\n";
        return fail(__LINE__);
    }

    PsxGpu stp_polygon_gpu{};
    stp_polygon_gpu.vram().write_pixel(5U, 5U, 0x801FU);
    stp_polygon_gpu.vram().write_pixel(12U, 12U, 0x7C00U);
    const std::array<std::uint32_t, 7U> stp_polygon_packet{
        0x250000F8U, (10U << 16U) | 10U, (5U << 8U) | 5U,
        (10U << 16U) | 16U, (0x100U << 16U) | (5U << 8U) | 5U,
        (16U << 16U) | 10U, (5U << 8U) | 5U
    };
    for (const auto word : stp_polygon_packet) {
        if (stp_polygon_gpu.write_gp0(word) != MemoryAccess::success) {
            std::cerr << "Textured polygon STP packet rejected at word "
                      << word << "\\n";
            return fail(__LINE__);
        }
    }
    if (stp_polygon_gpu.vram().read_pixel(12U, 12U) != 0xBC0FU) {
        std::cerr << "Textured polygon STP blend failed: "
                  << stp_polygon_gpu.vram().read_pixel(12U, 12U) << "\\n";
        return fail(__LINE__);
    }

    PsxGpu gpu{};
    // GP0(02h): red=0x33, green=0x22, blue=0x11.
    // X=31 rounds down to 16; width=17 rounds up to 32 pixels.
    if (gpu.write_gp0(0x02112233U) != MemoryAccess::success)
        return fail(__LINE__);
    if (gpu.write_gp0((31U << 16U) | 31U) != MemoryAccess::success)
        return fail(__LINE__);
    if (gpu.vram().read_pixel(16U, 31U) != 0U) return fail(__LINE__);
    if (gpu.write_gp0((2U << 16U) | 17U) != MemoryAccess::success)
        return fail(__LINE__);

    constexpr std::uint16_t color =
        static_cast<std::uint16_t>(0x33U / 8U) |
        static_cast<std::uint16_t>((0x22U / 8U) << 5U) |
        static_cast<std::uint16_t>((0x11U / 8U) << 10U);
    if (gpu.vram().read_pixel(16U, 31U) != color ||
        gpu.vram().read_pixel(47U, 32U) != color ||
        gpu.vram().read_pixel(48U, 31U) != 0U ||
        gpu.vram().read_pixel(16U, 33U) != 0U) return fail(__LINE__);

    // Fill wraps at the 1024x512 VRAM edges.
    PsxGpu wrap_gpu{};
    if (wrap_gpu.write_gp0(0x020000FFU) != MemoryAccess::success ||
        wrap_gpu.write_gp0((511U << 16U) | 1008U) != MemoryAccess::success ||
        wrap_gpu.write_gp0((2U << 16U) | 17U) != MemoryAccess::success)
        return fail(__LINE__);
    const auto wrap_color = static_cast<std::uint16_t>(31U);
    if (wrap_gpu.vram().read_pixel(1008U, 511U) != wrap_color ||
        wrap_gpu.vram().read_pixel(0U, 511U) != wrap_color ||
        wrap_gpu.vram().read_pixel(15U, 0U) != wrap_color ||
        wrap_gpu.vram().read_pixel(16U, 0U) != 0U) return fail(__LINE__);

    // Zero width and zero height are no-op fills.
    PsxGpu empty_gpu{};
    if (empty_gpu.write_gp0(0x020000FFU) != MemoryAccess::success ||
        empty_gpu.write_gp0(0U) != MemoryAccess::success ||
        empty_gpu.write_gp0(1U) != MemoryAccess::success ||
        empty_gpu.vram().read_pixel(0U, 0U) != 0U) return fail(__LINE__);

    // GP0(80h): VRAM-to-VRAM copy and E6 mask behavior.
    PsxGpu copy_gpu{};
    if (copy_gpu.write_gp0(0x020000FFU) != MemoryAccess::success ||
        copy_gpu.write_gp0((4U << 16U) | 32U) != MemoryAccess::success ||
        copy_gpu.write_gp0((2U << 16U) | 4U) != MemoryAccess::success) {
        std::cerr << "GPU copy source fill setup failed\n";
        return fail(__LINE__);
    }
    if (copy_gpu.write_gp0(0x80000000U) != MemoryAccess::success ||
        copy_gpu.write_gp0((4U << 16U) | 32U) != MemoryAccess::success ||
        copy_gpu.write_gp0((5U << 16U) | 100U) != MemoryAccess::success ||
        copy_gpu.write_gp0((2U << 16U) | 4U) != MemoryAccess::success) {
        std::cerr << "GPU VRAM copy packet failed\n";
        return fail(__LINE__);
    }
    if (copy_gpu.vram().read_pixel(101U, 5U) != 31U ||
        copy_gpu.vram().read_pixel(103U, 6U) != 31U ||
        copy_gpu.vram().read_pixel(104U, 5U) != 0U) {
        std::cerr << "GPU VRAM copy pixels mismatch: "
                  << copy_gpu.vram().read_pixel(101U, 5U) << ", "
                  << copy_gpu.vram().read_pixel(103U, 6U) << ", "
                  << copy_gpu.vram().read_pixel(104U, 5U) << "\n";
        return fail(__LINE__);
    }

    if (copy_gpu.write_gp0(0xE6000001U) != MemoryAccess::success ||
        copy_gpu.write_gp0(0x80000000U) != MemoryAccess::success ||
        copy_gpu.write_gp0((4U << 16U) | 32U) != MemoryAccess::success ||
        copy_gpu.write_gp0((8U << 16U) | 120U) != MemoryAccess::success ||
        copy_gpu.write_gp0((1U << 16U) | 2U) != MemoryAccess::success) {
        std::cerr << "GPU E6 set-mask copy packet failed\n";
        return fail(__LINE__);
    }
    if (copy_gpu.vram().read_pixel(120U, 8U) != 0x801FU) {
        std::cerr << "GPU E6 set-mask pixel mismatch: "
                  << copy_gpu.vram().read_pixel(120U, 8U) << "\n";
        return fail(__LINE__);
    }
    if (copy_gpu.write_gp0(0xE6000002U) != MemoryAccess::success ||
        copy_gpu.write_gp0(0x80000000U) != MemoryAccess::success ||
        copy_gpu.write_gp0((4U << 16U) | 32U) != MemoryAccess::success ||
        copy_gpu.write_gp0((8U << 16U) | 120U) != MemoryAccess::success ||
        copy_gpu.write_gp0((1U << 16U) | 2U) != MemoryAccess::success) {
        std::cerr << "GPU E6 check-mask copy packet failed\n";
        return fail(__LINE__);
    }
    if (copy_gpu.vram().read_pixel(120U, 8U) != 0x801FU) {
        std::cerr << "GPU E6 check-mask overwrite mismatch\n";
        return fail(__LINE__);
    }

    // GP0(A0h): streamed CPU-to-VRAM upload, packed low/high halfwords,
    // odd-pixel padding, VRAM wrapping, and E6 mask handling.
    PsxGpu upload_gpu{};
    if (upload_gpu.write_gp0(0xA0000000U) != MemoryAccess::success ||
        upload_gpu.write_gp0((10U << 16U) | 200U) != MemoryAccess::success ||
        upload_gpu.write_gp0((1U << 16U) | 3U) != MemoryAccess::success ||
        upload_gpu.write_gp0(0x22221111U) != MemoryAccess::success ||
        upload_gpu.write_gp0(0xDEAD3333U) != MemoryAccess::success) {
        std::cerr << "GPU CPU-to-VRAM upload packet failed\n";
        return fail(__LINE__);
    }
    if (upload_gpu.vram().read_pixel(200U, 10U) != 0x1111U ||
        upload_gpu.vram().read_pixel(201U, 10U) != 0x2222U ||
        upload_gpu.vram().read_pixel(202U, 10U) != 0x3333U) {
        std::cerr << "GPU CPU-to-VRAM pixel order/padding mismatch\n";
        return fail(__LINE__);
    }

    // The odd high-halfword padding must not consume the next GP0 command.
    if (upload_gpu.write_gp0(0x020000FFU) != MemoryAccess::success ||
        upload_gpu.write_gp0((20U << 16U) | 200U) != MemoryAccess::success ||
        upload_gpu.write_gp0((1U << 16U) | 1U) != MemoryAccess::success ||
        upload_gpu.vram().read_pixel(192U, 20U) != 31U) {
        std::cerr << "GPU CPU-to-VRAM stream termination failed\n";
        return fail(__LINE__);
    }

    // Transfers wrap X/Y independently and obey GP0(E6h) mask bits.
    if (upload_gpu.write_gp0(0xE6000000U) != MemoryAccess::success ||
        upload_gpu.write_gp0(0xA0000000U) != MemoryAccess::success ||
        upload_gpu.write_gp0((511U << 16U) | 1023U) != MemoryAccess::success ||
        upload_gpu.write_gp0((1U << 16U) | 2U) != MemoryAccess::success ||
        upload_gpu.write_gp0(0x22221111U) != MemoryAccess::success ||
        upload_gpu.vram().read_pixel(1023U, 511U) != 0x1111U ||
        upload_gpu.vram().read_pixel(0U, 511U) != 0x2222U) {
        std::cerr << "GPU CPU-to-VRAM wrap mismatch\n";
        return fail(__LINE__);
    }

    if (upload_gpu.write_gp0(0xE6000001U) != MemoryAccess::success ||
        upload_gpu.write_gp0(0xA0000000U) != MemoryAccess::success ||
        upload_gpu.write_gp0((30U << 16U) | 400U) != MemoryAccess::success ||
        upload_gpu.write_gp0((1U << 16U) | 1U) != MemoryAccess::success ||
        upload_gpu.write_gp0(0x00001234U) != MemoryAccess::success ||
        upload_gpu.vram().read_pixel(400U, 30U) != 0x9234U) {
        std::cerr << "GPU CPU-to-VRAM set-mask mismatch\n";
        return fail(__LINE__);
    }
    if (upload_gpu.write_gp0(0xE6000002U) != MemoryAccess::success ||
        upload_gpu.write_gp0(0xA0000000U) != MemoryAccess::success ||
        upload_gpu.write_gp0((30U << 16U) | 400U) != MemoryAccess::success ||
        upload_gpu.write_gp0((1U << 16U) | 1U) != MemoryAccess::success ||
        upload_gpu.write_gp0(0x00005678U) != MemoryAccess::success ||
        upload_gpu.vram().read_pixel(400U, 30U) != 0x9234U) {
        std::cerr << "GPU CPU-to-VRAM check-mask mismatch\n";
        return fail(__LINE__);
    }

    // Texture sampling: 4-bit and 8-bit indexed CLUT lookup, 15-bit direct
    // color, zero-index transparency, and unsupported depth rejection.
    PsxGpu texture_gpu{};
    constexpr std::uint16_t clut = static_cast<std::uint16_t>((40U << 6U) | 2U);
    constexpr std::uint32_t clut_x = 2U * 16U;
    constexpr std::uint32_t clut_y = 40U;
    texture_gpu.vram().write_pixel(clut_x + 1U, clut_y, 0x1234U);
    texture_gpu.vram().write_pixel(clut_x + 2U, clut_y, 0x5678U);
    texture_gpu.vram().write_pixel(0U, 0U, 0x0001U); // 4bpp: index 1 at U=0, index 0 at U=1.
    texture_gpu.vram().write_pixel(1U, 0U, 0x0002U); // 4bpp: index 2 at U=4.
    if (texture_gpu.sample_texture(0x0000U, clut, 0U, 0U) != 0x1234U ||
        texture_gpu.sample_texture(0x0000U, clut, 4U, 0U) != 0x5678U ||
        texture_gpu.sample_texture(0x0000U, clut, 1U, 0U) != 0U)
        return fail(__LINE__);

    texture_gpu.vram().write_pixel(64U, 0U, 0x00000201U);
    if (texture_gpu.sample_texture(0x0081U, clut, 0U, 0U) != 0x1234U ||
        texture_gpu.sample_texture(0x0081U, clut, 1U, 0U) != 0x5678U)
        return fail(__LINE__);

    texture_gpu.vram().write_pixel(64U + 7U, 256U + 9U, 0x6B4DU);
    if (texture_gpu.sample_texture(0x0111U, clut, 7U, 9U) != 0x6B4DU ||
        texture_gpu.sample_texture(0x0191U, clut, 7U, 9U) != 0U)
        return fail(__LINE__);

    // GP0(E2h) texture window applies 8-texel mask/offset fields to U and V.
    PsxGpu window_gpu{};
    window_gpu.vram().write_pixel(clut_x + 3U, clut_y, 0x9ABCU);
    window_gpu.vram().write_pixel(2U, 8U, 0x0003U);
    if (window_gpu.write_gp0(0xE2000000U | 1U | (1U << 5U) |
                            (1U << 10U) | (1U << 15U)) != MemoryAccess::success ||
        window_gpu.sample_texture(0x0000U, clut, 0U, 0U) != 0x9ABCU ||
        window_gpu.sample_texture(0x0000U, clut, 8U, 8U) != 0x9ABCU)
        return fail(__LINE__);

    // Opaque textured rectangles use the E1 texture page and UV/CLUT packet.
    PsxGpu textured_rect_gpu{};
    const auto rect_xy = [](std::uint32_t x, std::uint32_t y) noexcept {
        return (y << 16U) | x;
    };
    textured_rect_gpu.vram().write_pixel(10U, 20U, 0x001FU);
    textured_rect_gpu.vram().write_pixel(11U, 20U, 0x0000U);
    textured_rect_gpu.vram().write_pixel(10U, 21U, 0x7C00U);
    textured_rect_gpu.vram().write_pixel(100U, 100U, 0x03E0U);
    textured_rect_gpu.vram().write_pixel(101U, 100U, 0x03E0U);
    const auto tex_e1 = textured_rect_gpu.write_gp0(0xE1000100U);
    const auto tex_cmd = textured_rect_gpu.write_gp0(0x64808080U);
    const auto tex_xy = textured_rect_gpu.write_gp0(rect_xy(100U, 100U));
    const auto tex_uv = textured_rect_gpu.write_gp0((20U << 8U) | 10U);
    const auto tex_wh = textured_rect_gpu.write_gp0((1U << 16U) | 2U);
    const auto tex_red = textured_rect_gpu.vram().read_pixel(100U, 100U);
    const auto tex_transparent = textured_rect_gpu.vram().read_pixel(101U, 100U);
    if (tex_e1 != MemoryAccess::success || tex_cmd != MemoryAccess::success ||
        tex_xy != MemoryAccess::success || tex_uv != MemoryAccess::success ||
        tex_wh != MemoryAccess::success || tex_red != 0x001FU ||
        tex_transparent != 0x03E0U) {
        std::cerr << "Textured variable rectangle failed: "
                  << static_cast<int>(tex_e1) << ","
                  << static_cast<int>(tex_cmd) << ","
                  << static_cast<int>(tex_xy) << ","
                  << static_cast<int>(tex_uv) << ","
                  << static_cast<int>(tex_wh) << ", pixels="
                  << tex_red << "," << tex_transparent << "\\n";
        return fail(__LINE__);
    }

    // Fixed-size 1x1 textured rectangle command.
    const auto fixed_cmd = textured_rect_gpu.write_gp0(0x6C808080U);
    const auto fixed_xy = textured_rect_gpu.write_gp0(rect_xy(102U, 100U));
    const auto fixed_uv = textured_rect_gpu.write_gp0((20U << 8U) | 10U);
    const auto fixed_pixel = textured_rect_gpu.vram().read_pixel(102U, 100U);
    if (fixed_cmd != MemoryAccess::success || fixed_xy != MemoryAccess::success ||
        fixed_uv != MemoryAccess::success || fixed_pixel != 0x001FU) {
        std::cerr << "Textured fixed rectangle failed: "
                  << static_cast<int>(fixed_cmd) << ","
                  << static_cast<int>(fixed_xy) << ","
                  << static_cast<int>(fixed_uv) << ", pixel="
                  << fixed_pixel << "\\n";
        return fail(__LINE__);
    }

    // Fixed 8x8 and 16x16 textured rectangle variants advance UVs per pixel.
    textured_rect_gpu.vram().write_pixel(17U, 27U, 0x03E0U);
    textured_rect_gpu.vram().write_pixel(25U, 35U, 0x7C00U);
    if (textured_rect_gpu.write_gp0(0x74808080U) != MemoryAccess::success ||
        textured_rect_gpu.write_gp0(rect_xy(120U, 120U)) != MemoryAccess::success ||
        textured_rect_gpu.write_gp0((20U << 8U) | 10U) != MemoryAccess::success ||
        textured_rect_gpu.vram().read_pixel(127U, 127U) != 0x03E0U ||
        textured_rect_gpu.write_gp0(0x7C808080U) != MemoryAccess::success ||
        textured_rect_gpu.write_gp0(rect_xy(140U, 140U)) != MemoryAccess::success ||
        textured_rect_gpu.write_gp0((20U << 8U) | 10U) != MemoryAccess::success ||
        textured_rect_gpu.vram().read_pixel(155U, 155U) != 0x7C00U)
        return fail(__LINE__);

    // E6 mask-check prevents a textured rectangle from overwriting a masked pixel.
    textured_rect_gpu.vram().write_pixel(300U, 300U, 0x83E0U);
    if (textured_rect_gpu.write_gp0(0xE6000002U) != MemoryAccess::success ||
        textured_rect_gpu.write_gp0(0x6C808080U) != MemoryAccess::success ||
        textured_rect_gpu.write_gp0(rect_xy(300U, 300U)) != MemoryAccess::success ||
        textured_rect_gpu.write_gp0((20U << 8U) | 10U) != MemoryAccess::success ||
        textured_rect_gpu.vram().read_pixel(300U, 300U) != 0x83E0U)
        return fail(__LINE__);

    // Indexed 4-bit texture rectangle resolves through its packet CLUT.
    PsxGpu indexed_rect_gpu{};
    constexpr std::uint16_t indexed_clut =
        static_cast<std::uint16_t>((40U << 6U) | 2U);
    indexed_rect_gpu.vram().write_pixel(0U, 0U, 0x0001U);
    indexed_rect_gpu.vram().write_pixel(33U, 40U, 0x03E0U);
    if (indexed_rect_gpu.write_gp0(0xE1000000U) != MemoryAccess::success ||
        indexed_rect_gpu.write_gp0(0x64808080U) != MemoryAccess::success ||
        indexed_rect_gpu.write_gp0(rect_xy(200U, 200U)) != MemoryAccess::success ||
        indexed_rect_gpu.write_gp0(
            (static_cast<std::uint32_t>(indexed_clut) << 16U)) != MemoryAccess::success ||
        indexed_rect_gpu.write_gp0((1U << 16U) | 1U) != MemoryAccess::success ||
        indexed_rect_gpu.vram().read_pixel(200U, 200U) != 0x03E0U)
        return fail(__LINE__);

    // Opaque textured triangle: UV interpolation, texture-page decode,
    // modulation and transparent texel preservation.
    PsxGpu textured_triangle_gpu{};
    for (std::uint32_t y = 10U; y <= 14U; ++y)
        for (std::uint32_t x = 10U; x <= 14U; ++x)
            textured_triangle_gpu.vram().write_pixel(x, y, 0x001FU);
    textured_triangle_gpu.vram().write_pixel(11U, 10U, 0x0000U);
    textured_triangle_gpu.vram().write_pixel(101U, 100U, 0x03E0U);
    const auto tri_words = {
        0x24808080U, rect_xy(100U, 100U), (10U << 8U) | 10U,
        rect_xy(104U, 100U), (0x100U << 16U) | (10U << 8U) | 14U,
        rect_xy(100U, 104U), (14U << 8U) | 10U
    };
    bool triangle_ok = true;
    for (const auto word : tri_words)
        triangle_ok = triangle_ok &&
            textured_triangle_gpu.write_gp0(word) == MemoryAccess::success;
    const auto triangle_red =
        textured_triangle_gpu.vram().read_pixel(100U, 100U);
    const auto triangle_transparent =
        textured_triangle_gpu.vram().read_pixel(101U, 100U);
    if (!triangle_ok || triangle_red != 0x001FU ||
        triangle_transparent != 0x03E0U) {
        std::cerr << "Textured triangle failed: ok=" << triangle_ok
                  << " red=" << triangle_red
                  << " transparent=" << triangle_transparent << "\\n";
        return fail(__LINE__);
    }

    // Opaque raw-textured quad consumes all nine packet words and rasterizes
    // both triangles, including the fourth vertex region.
    PsxGpu textured_quad_gpu{};
    for (std::uint32_t y = 30U; y <= 34U; ++y)
        for (std::uint32_t x = 30U; x <= 34U; ++x)
            textured_quad_gpu.vram().write_pixel(x, y, 0x7C00U);
    const auto quad_words = {
        0x2E808080U, rect_xy(200U, 200U), (30U << 8U) | 30U,
        rect_xy(204U, 200U), (0x100U << 16U) | (30U << 8U) | 34U,
        rect_xy(200U, 204U), (34U << 8U) | 30U,
        rect_xy(204U, 204U), (34U << 8U) | 34U
    };
    bool quad_ok = true;
    for (const auto word : quad_words)
        quad_ok = quad_ok &&
            textured_quad_gpu.write_gp0(word) == MemoryAccess::success;
    const auto quad_pixel = textured_quad_gpu.vram().read_pixel(203U, 203U);
    if (!quad_ok || quad_pixel != 0x7C00U) {
        std::cerr << "Textured quad failed: ok=" << quad_ok
                  << " pixel=" << quad_pixel << "\\n";
        return fail(__LINE__);
    }

    // Gouraud-textured triangle: per-vertex RGB modulation interpolates
    // across a direct-color white texture.
    PsxGpu gouraud_textured_triangle_gpu{};
    for (std::uint32_t y = 50U; y <= 54U; ++y)
        for (std::uint32_t x = 50U; x <= 54U; ++x)
            gouraud_textured_triangle_gpu.vram().write_pixel(x, y, 0x7FFFU);
    const std::array<std::uint32_t, 9U> gouraud_textured_triangle_packet{
        0x340000FFU, rect_xy(300U, 300U), (50U << 8U) | 50U,
        0x0000FF00U, rect_xy(304U, 300U),
        (0x100U << 16U) | (50U << 8U) | 54U,
        0x00FF0000U, rect_xy(300U, 304U), (54U << 8U) | 50U
    };
    bool gouraud_textured_triangle_ok = true;
    for (const auto word : gouraud_textured_triangle_packet)
        gouraud_textured_triangle_ok = gouraud_textured_triangle_ok &&
            gouraud_textured_triangle_gpu.write_gp0(word) == MemoryAccess::success;
    const auto near_red = gouraud_textured_triangle_gpu.vram().read_pixel(300U, 300U);
    const auto near_green = gouraud_textured_triangle_gpu.vram().read_pixel(303U, 300U);
    if (!gouraud_textured_triangle_ok ||
        (near_red & 0x1FU) <= ((near_red >> 5U) & 0x1FU) ||
        ((near_green >> 5U) & 0x1FU) <= (near_green & 0x1FU)) {
        std::cerr << "Gouraud-textured triangle gradient failed: "
                  << near_red << ", " << near_green << "\\n";
        return fail(__LINE__);
    }

    // Raw Gouraud-textured quad consumes twelve words and bypasses vertex
    // modulation while drawing the second triangle and fourth vertex.
    PsxGpu gouraud_textured_quad_gpu{};
    for (std::uint32_t y = 30U; y <= 34U; ++y)
        for (std::uint32_t x = 30U; x <= 34U; ++x)
            gouraud_textured_quad_gpu.vram().write_pixel(x, y, 0x7FFFU);
    const std::array<std::uint32_t, 12U> gouraud_textured_quad_packet{
        0x3E000000U, rect_xy(400U, 400U), (30U << 8U) | 30U,
        0x00000000U, rect_xy(404U, 400U),
        (0x100U << 16U) | (30U << 8U) | 34U,
        0x00000000U, rect_xy(400U, 404U), (34U << 8U) | 30U,
        0x00000000U, rect_xy(404U, 404U), (34U << 8U) | 34U
    };
    bool gouraud_textured_quad_ok = true;
    for (const auto word : gouraud_textured_quad_packet)
        gouraud_textured_quad_ok = gouraud_textured_quad_ok &&
            gouraud_textured_quad_gpu.write_gp0(word) == MemoryAccess::success;
    if (!gouraud_textured_quad_ok ||
        gouraud_textured_quad_gpu.vram().read_pixel(403U, 403U) != 0x7FFFU)
        return fail(__LINE__);

    // Semi-transparent Gouraud-textured polygons blend only STP-set texels.
    PsxGpu semi_gouraud_textured_gpu{};
    if (semi_gouraud_textured_gpu.write_gp0(0xE1000000U) != MemoryAccess::success)
        return fail(__LINE__);
    for (std::uint32_t y = 70U; y <= 74U; ++y)
        for (std::uint32_t x = 70U; x <= 74U; ++x)
            semi_gouraud_textured_gpu.vram().write_pixel(x, y, 0x801FU);
    semi_gouraud_textured_gpu.vram().write_pixel(500U, 500U, 0x7C00U);
    const std::array<std::uint32_t, 9U> semi_gouraud_textured_packet{
        0x350000FFU, rect_xy(500U, 500U), (70U << 8U) | 70U,
        0x0000FFFFU, rect_xy(504U, 500U),
        (0x100U << 16U) | (70U << 8U) | 74U,
        0x00FFFFFFU, rect_xy(500U, 504U), (74U << 8U) | 70U
    };
    bool semi_gouraud_textured_ok = true;
    for (const auto word : semi_gouraud_textured_packet)
        semi_gouraud_textured_ok = semi_gouraud_textured_ok &&
            semi_gouraud_textured_gpu.write_gp0(word) == MemoryAccess::success;
    const auto semi_gouraud_textured_pixel =
        semi_gouraud_textured_gpu.vram().read_pixel(500U, 500U);
    if (!semi_gouraud_textured_ok || semi_gouraud_textured_pixel != 0xBC0FU) {
        std::cerr << "Gouraud-textured STP blend mismatch: packet="
                  << semi_gouraud_textured_ok << " pixel="
                  << semi_gouraud_textured_pixel << "\\n";
        return fail(__LINE__);
    }

    // Drawing-environment state and GPU IRQ1 command.
    nemesis::mips::InterruptController interrupts{};
    PsxGpu irq_gpu{&interrupts};
    if (irq_gpu.write_gp0(0xE1000400U) != MemoryAccess::success ||
        irq_gpu.drawing_environment(0xE1U) != 0xE1000400U ||
        irq_gpu.write_gp0(0x1F000000U) != MemoryAccess::success ||
        (interrupts.status() & (1U << 1U)) == 0U) return fail(__LINE__);

    // GPU IRQ1 is I_STAT bit 1, distinct from VBlank bit 0.
    if ((interrupts.status() & 1U) != 0U) return fail(__LINE__);

    // Unimplemented GP0 drawing-environment commands remain rejected.
    if (irq_gpu.write_gp0(0x03000000U) != MemoryAccess::success ||
        irq_gpu.write_gp0(0xE7000000U) != MemoryAccess::unmapped ||
        irq_gpu.write_gp0(0x33000000U) != MemoryAccess::unmapped ||
        irq_gpu.write_gp0(0x3B000000U) != MemoryAccess::unmapped)
        return fail(__LINE__);

    // Flat opaque untextured triangle: E3/E4 clip rectangle and E5 offset.
    PsxGpu triangle_gpu{};
    const auto xy = [](std::uint32_t x, std::uint32_t y) noexcept {
        return (y << 16U) | x;
    };
    if (triangle_gpu.write_gp0(0xE3003C0FU) != MemoryAccess::success ||
        triangle_gpu.write_gp0(0xE4006419U) != MemoryAccess::success ||
        triangle_gpu.write_gp0(0xE5001802U) != MemoryAccess::success ||
        triangle_gpu.write_gp0(0x200000FFU) != MemoryAccess::success ||
        triangle_gpu.write_gp0(xy(10U, 10U)) != MemoryAccess::success ||
        triangle_gpu.write_gp0(xy(30U, 10U)) != MemoryAccess::success ||
        triangle_gpu.write_gp0(xy(10U, 30U)) != MemoryAccess::success) {
        std::cerr << "GPU flat triangle packet failed\\n";
        return fail(__LINE__);
    }
    if (triangle_gpu.vram().read_pixel(16U, 17U) != 31U ||
        triangle_gpu.vram().read_pixel(26U, 20U) != 0U ||
        triangle_gpu.vram().read_pixel(14U, 20U) != 0U) {
        std::cerr << "GPU flat triangle pixels: "
                  << triangle_gpu.vram().read_pixel(16U, 17U) << ", "
                  << triangle_gpu.vram().read_pixel(26U, 20U) << ", "
                  << triangle_gpu.vram().read_pixel(14U, 20U) << "\\n";
        return fail(__LINE__);
    }

    // Opaque Gouraud triangle interpolates RGB888 vertex colors into RGB555.
    PsxGpu gouraud_gpu{};
    if (gouraud_gpu.write_gp0(0x300000FFU) != MemoryAccess::success ||
        gouraud_gpu.write_gp0(xy(100U, 100U)) != MemoryAccess::success ||
        gouraud_gpu.write_gp0(0x0000FF00U) != MemoryAccess::success ||
        gouraud_gpu.write_gp0(xy(110U, 100U)) != MemoryAccess::success ||
        gouraud_gpu.write_gp0(0x00FF0000U) != MemoryAccess::success ||
        gouraud_gpu.write_gp0(xy(100U, 110U)) != MemoryAccess::success ||
        gouraud_gpu.vram().read_pixel(102U, 102U) != 0x1CEFU)
        return fail(__LINE__);
    if (gouraud_gpu.write_gp0(0x330000FFU) != MemoryAccess::unmapped)
        return fail(__LINE__);

    // GP0(E1h) bit 9 enables the documented 4x4 ordered dither matrix.
    PsxGpu dither_gouraud_gpu{};
    if (dither_gouraud_gpu.write_gp0(0xE1000200U) != MemoryAccess::success ||
        dither_gouraud_gpu.write_gp0(0x3000007FU) != MemoryAccess::success ||
        dither_gouraud_gpu.write_gp0(xy(100U, 100U)) != MemoryAccess::success ||
        dither_gouraud_gpu.write_gp0(0x0000007FU) != MemoryAccess::success ||
        dither_gouraud_gpu.write_gp0(xy(110U, 100U)) != MemoryAccess::success ||
        dither_gouraud_gpu.write_gp0(0x0000007FU) != MemoryAccess::success ||
        dither_gouraud_gpu.write_gp0(xy(100U, 110U)) != MemoryAccess::success ||
        (dither_gouraud_gpu.vram().read_pixel(100U, 100U) & 0x1FU) != 15U ||
        (dither_gouraud_gpu.vram().read_pixel(103U, 100U) & 0x1FU) != 16U) {
        std::cerr << "GPU Gouraud dither mismatch: "
                  << (dither_gouraud_gpu.vram().read_pixel(100U, 100U) & 0x1FU)
                  << ", "
                  << (dither_gouraud_gpu.vram().read_pixel(103U, 100U) & 0x1FU)
                  << "\n";
        return fail(__LINE__);
    }

    // Lines are dithered even when flat shaded; coordinates select matrix cells.
    PsxGpu dither_line_gpu{};
    if (dither_line_gpu.write_gp0(0xE1000200U) != MemoryAccess::success ||
        dither_line_gpu.write_gp0(0x4000007FU) != MemoryAccess::success ||
        dither_line_gpu.write_gp0(xy(0U, 0U)) != MemoryAccess::success ||
        dither_line_gpu.write_gp0(xy(3U, 0U)) != MemoryAccess::success ||
        dither_line_gpu.write_gp0(0x4000007FU) != MemoryAccess::success ||
        dither_line_gpu.write_gp0(xy(0U, 1U)) != MemoryAccess::success ||
        dither_line_gpu.write_gp0(xy(3U, 1U)) != MemoryAccess::success ||
        (dither_line_gpu.vram().read_pixel(0U, 0U) & 0x1FU) != 15U ||
        (dither_line_gpu.vram().read_pixel(3U, 0U) & 0x1FU) != 16U ||
        (dither_line_gpu.vram().read_pixel(0U, 1U) & 0x1FU) != 16U ||
        (dither_line_gpu.vram().read_pixel(1U, 1U) & 0x1FU) != 15U) {
        std::cerr << "GPU flat-line dither mismatch: "
                  << (dither_line_gpu.vram().read_pixel(0U, 0U) & 0x1FU) << ", "
                  << (dither_line_gpu.vram().read_pixel(3U, 0U) & 0x1FU) << ", "
                  << (dither_line_gpu.vram().read_pixel(0U, 1U) & 0x1FU) << ", "
                  << (dither_line_gpu.vram().read_pixel(1U, 1U) & 0x1FU) << "\n";
        return fail(__LINE__);
    }

    // Gouraud quad consumes four color/vertex pairs and rasterizes both halves.
    PsxGpu gouraud_quad_gpu{};
    if (gouraud_quad_gpu.write_gp0(0x380000FFU) != MemoryAccess::success ||
        gouraud_quad_gpu.write_gp0(xy(200U, 200U)) != MemoryAccess::success ||
        gouraud_quad_gpu.write_gp0(0x0000FF00U) != MemoryAccess::success ||
        gouraud_quad_gpu.write_gp0(xy(210U, 200U)) != MemoryAccess::success ||
        gouraud_quad_gpu.write_gp0(0x00FF0000U) != MemoryAccess::success ||
        gouraud_quad_gpu.write_gp0(xy(210U, 210U)) != MemoryAccess::success ||
        gouraud_quad_gpu.write_gp0(0x00FFFFFFU) != MemoryAccess::success ||
        gouraud_quad_gpu.write_gp0(xy(200U, 210U)) != MemoryAccess::success ||
        gouraud_quad_gpu.vram().read_pixel(205U, 205U) == 0U)
        return fail(__LINE__);

    // GP0(50h): opaque Gouraud line interpolates between RGB888 endpoint colors.
    PsxGpu gouraud_line_gpu{};
    if (gouraud_line_gpu.write_gp0(0x500000FFU) != MemoryAccess::success ||
        gouraud_line_gpu.write_gp0(xy(300U, 300U)) != MemoryAccess::success ||
        gouraud_line_gpu.write_gp0(0x0000FF00U) != MemoryAccess::success ||
        gouraud_line_gpu.write_gp0(xy(304U, 300U)) != MemoryAccess::success ||
        gouraud_line_gpu.vram().read_pixel(300U, 300U) != 31U ||
        gouraud_line_gpu.vram().read_pixel(302U, 300U) != 0x01EFU ||
        gouraud_line_gpu.vram().read_pixel(304U, 300U) != 0x03E0U)
        return fail(__LINE__);
    if (gouraud_line_gpu.write_gp0(0x540000FFU) != MemoryAccess::unmapped)
        return fail(__LINE__);

    // GP0(58h): Gouraud polyline alternates vertex colors and coordinates,
    // then terminates with 50005000h. Shared vertices retain their endpoint color.
    PsxGpu gouraud_polyline_gpu{};
    if (gouraud_polyline_gpu.write_gp0(0x580000FFU) != MemoryAccess::success ||
        gouraud_polyline_gpu.write_gp0(xy(400U, 400U)) != MemoryAccess::success ||
        gouraud_polyline_gpu.write_gp0(0x0000FF00U) != MemoryAccess::success ||
        gouraud_polyline_gpu.write_gp0(xy(404U, 400U)) != MemoryAccess::success ||
        gouraud_polyline_gpu.write_gp0(0x00FF0000U) != MemoryAccess::success ||
        gouraud_polyline_gpu.write_gp0(xy(408U, 400U)) != MemoryAccess::success ||
        gouraud_polyline_gpu.write_gp0(0x50005000U) != MemoryAccess::success)
        return fail(__LINE__);
    if (gouraud_polyline_gpu.vram().read_pixel(400U, 400U) != 31U ||
        gouraud_polyline_gpu.vram().read_pixel(402U, 400U) != 0x01EFU ||
        gouraud_polyline_gpu.vram().read_pixel(404U, 400U) != 0x03E0U ||
        gouraud_polyline_gpu.vram().read_pixel(406U, 400U) != 0x3DE0U ||
        gouraud_polyline_gpu.vram().read_pixel(408U, 400U) != 0x7C00U)
        return fail(__LINE__);
    if (gouraud_polyline_gpu.write_gp0(0x5C0000FFU) != MemoryAccess::unmapped)
        return fail(__LINE__);

    // Flat opaque quad is split into two triangles and honors E6 mask bits.
    PsxGpu quad_gpu{};
    if (quad_gpu.write_gp0(0xE6000001U) != MemoryAccess::success ||
        quad_gpu.write_gp0(0x280000FFU) != MemoryAccess::success ||
        quad_gpu.write_gp0(xy(40U, 40U)) != MemoryAccess::success ||
        quad_gpu.write_gp0(xy(50U, 40U)) != MemoryAccess::success ||
        quad_gpu.write_gp0(xy(50U, 50U)) != MemoryAccess::success ||
        quad_gpu.write_gp0(xy(40U, 50U)) != MemoryAccess::success) {
        std::cerr << "GPU flat quad packet failed\\n";
        return fail(__LINE__);
    }
    if (quad_gpu.vram().read_pixel(45U, 45U) != 0x801FU ||
        quad_gpu.vram().read_pixel(39U, 45U) != 0U ||
        quad_gpu.vram().read_pixel(51U, 45U) != 0U) {
        std::cerr << "GPU flat quad pixels: "
                  << quad_gpu.vram().read_pixel(45U, 45U) << ", "
                  << quad_gpu.vram().read_pixel(39U, 45U) << ", "
                  << quad_gpu.vram().read_pixel(51U, 45U) << "\\n";
        return fail(__LINE__);
    }
    if (quad_gpu.write_gp0(0xE6000002U) != MemoryAccess::success ||
        quad_gpu.write_gp0(0x20000000U) != MemoryAccess::success ||
        quad_gpu.write_gp0(xy(40U, 40U)) != MemoryAccess::success ||
        quad_gpu.write_gp0(xy(50U, 40U)) != MemoryAccess::success ||
        quad_gpu.write_gp0(xy(40U, 50U)) != MemoryAccess::success ||
        quad_gpu.vram().read_pixel(45U, 45U) != 0x801FU)
        return fail(__LINE__);

    // Flat rectangles: variable-size and fixed 8x8 modes, clipped to VRAM.
    PsxGpu rectangle_gpu{};
    if (rectangle_gpu.write_gp0(0x600000FFU) != MemoryAccess::success ||
        rectangle_gpu.write_gp0(xy(60U, 60U)) != MemoryAccess::success ||
        rectangle_gpu.write_gp0((4U << 16U) | 5U) != MemoryAccess::success ||
        rectangle_gpu.vram().read_pixel(60U, 60U) != 31U ||
        rectangle_gpu.vram().read_pixel(64U, 63U) != 31U ||
        rectangle_gpu.vram().read_pixel(65U, 63U) != 0U)
        return fail(__LINE__);
    if (rectangle_gpu.write_gp0(0x700000FFU) != MemoryAccess::success ||
        rectangle_gpu.write_gp0(xy(80U, 80U)) != MemoryAccess::success ||
        rectangle_gpu.vram().read_pixel(87U, 87U) != 31U ||
        rectangle_gpu.vram().read_pixel(88U, 87U) != 0U)
        return fail(__LINE__);
    if (rectangle_gpu.write_gp0(0x690000FFU) != MemoryAccess::unmapped)
        return fail(__LINE__);

    // Opaque flat line includes both endpoints and obeys drawing-area clipping.
    PsxGpu line_gpu{};
    if (line_gpu.write_gp0(0xE300000AU) != MemoryAccess::success ||
        line_gpu.write_gp0(0xE4005014U) != MemoryAccess::success ||
        line_gpu.write_gp0(0x400000FFU) != MemoryAccess::success ||
        line_gpu.write_gp0(xy(8U, 15U)) != MemoryAccess::success ||
        line_gpu.write_gp0(xy(25U, 15U)) != MemoryAccess::success)
        return fail(__LINE__);
    if (line_gpu.vram().read_pixel(10U, 15U) != 31U ||
        line_gpu.vram().read_pixel(20U, 15U) != 31U ||
        line_gpu.vram().read_pixel(21U, 15U) != 0U)
        return fail(__LINE__);

    // Flat polyline: multiple joined segments terminated by 50005000h.
    PsxGpu polyline_gpu{};
    if (polyline_gpu.write_gp0(0x4800FF00U) != MemoryAccess::success ||
        polyline_gpu.write_gp0(xy(30U, 30U)) != MemoryAccess::success ||
        polyline_gpu.write_gp0(xy(34U, 30U)) != MemoryAccess::success ||
        polyline_gpu.write_gp0(xy(34U, 34U)) != MemoryAccess::success ||
        polyline_gpu.write_gp0(0x50005000U) != MemoryAccess::success)
        return fail(__LINE__);
    if (polyline_gpu.vram().read_pixel(32U, 30U) != 0x3E0U ||
        polyline_gpu.vram().read_pixel(34U, 32U) != 0x3E0U ||
        polyline_gpu.vram().read_pixel(30U, 34U) != 0U)
        return fail(__LINE__);
    if (polyline_gpu.write_gp0(0x440000FFU) != MemoryAccess::unmapped)
        return fail(__LINE__);

    // GP0 line vertices use signed 16-bit X/Y coordinate fields.
    PsxGpu signed_line_gpu{};
    if (signed_line_gpu.write_gp0(0x400000FFU) != MemoryAccess::success ||
        signed_line_gpu.write_gp0(xy(0xFFFEU, 25U)) != MemoryAccess::success ||
        signed_line_gpu.write_gp0(xy(4U, 25U)) != MemoryAccess::success ||
        signed_line_gpu.vram().read_pixel(0U, 25U) != 31U ||
        signed_line_gpu.vram().read_pixel(4U, 25U) != 31U ||
        signed_line_gpu.vram().read_pixel(1022U, 25U) != 0U)
        return fail(__LINE__);

    // Oversized polylines abort cleanly and do not consume the next GP0 command.
    PsxGpu bounded_polyline_gpu{};
    if (bounded_polyline_gpu.write_gp0(0x480000FFU) != MemoryAccess::success ||
        bounded_polyline_gpu.write_gp0(xy(1U, 1U)) != MemoryAccess::success)
        return fail(__LINE__);
    for (std::uint32_t i = 0U; i < 4095U; ++i) {
        if (bounded_polyline_gpu.write_gp0(xy(2U, 2U)) != MemoryAccess::success)
            return fail(__LINE__);
    }
    if (bounded_polyline_gpu.write_gp0(xy(3U, 3U)) != MemoryAccess::unmapped ||
        bounded_polyline_gpu.write_gp0(0x020000FFU) != MemoryAccess::success ||
        bounded_polyline_gpu.write_gp0(xy(16U, 16U)) != MemoryAccess::success ||
        bounded_polyline_gpu.write_gp0((1U << 16U) | 1U) != MemoryAccess::success ||
        bounded_polyline_gpu.vram().read_pixel(16U, 16U) != 31U)
        return fail(__LINE__);

    // GP1(10h..1Fh) internal-register reads are latched on GPUREAD.
    PsxGpu info_gpu{};
    PsxBus info_bus{&info_gpu};
    constexpr std::uint32_t gp0_port = 0x1F801810U;
    constexpr std::uint32_t gp1_port = 0x1F801814U;
    std::uint32_t gpu_info_value = 0U;
    if (info_bus.write32(gp0_port, 0xE205A5A5U) != MemoryAccess::success ||
        info_bus.write32(gp0_port, 0xE3123456U) != MemoryAccess::success ||
        info_bus.write32(gp0_port, 0xE4ABCDEFU) != MemoryAccess::success ||
        info_bus.write32(gp0_port, 0xE5123456U) != MemoryAccess::success ||
        info_bus.write32(gp1_port, 0x10000002U) != MemoryAccess::success ||
        info_bus.read32(gp0_port, gpu_info_value) != MemoryAccess::success ||
        gpu_info_value != 0x0005A5A5U)
        return fail(__LINE__);

    // A later GP0 write must not mutate the already latched information word.
    if (info_bus.write32(gp0_port, 0xE2000000U) != MemoryAccess::success ||
        info_bus.read32(gp0_port, gpu_info_value) != MemoryAccess::success ||
        gpu_info_value != 0x0005A5A5U)
        return fail(__LINE__);

    // GP1(1Fh) mirrors GP1(10h); drawing-area registers and offset are exposed.
    if (info_bus.write32(gp1_port, 0x1F000003U) != MemoryAccess::success ||
        info_bus.read32(gp0_port, gpu_info_value) != MemoryAccess::success ||
        gpu_info_value != 0x00023456U ||
        info_bus.write32(gp1_port, 0x10000004U) != MemoryAccess::success ||
        info_bus.read32(gp0_port, gpu_info_value) != MemoryAccess::success ||
        gpu_info_value != 0x000BCDEFU ||
        info_bus.write32(gp1_port, 0x10000005U) != MemoryAccess::success ||
        info_bus.read32(gp0_port, gpu_info_value) != MemoryAccess::success ||
        gpu_info_value != 0x00123456U)
        return fail(__LINE__);

    // The modeled retail v2 GPU reports version 2; v2 index 8 returns zero.
    if (info_bus.write32(gp1_port, 0x10000007U) != MemoryAccess::success ||
        info_bus.read32(gp0_port, gpu_info_value) != MemoryAccess::success ||
        gpu_info_value != 2U ||
        info_bus.write32(gp1_port, 0x10000018U) != MemoryAccess::success ||
        info_bus.read32(gp0_port, gpu_info_value) != MemoryAccess::success ||
        gpu_info_value != 0U)
        return fail(__LINE__);

    // Reserved indices preserve the previous GPUREAD latch.
    if (info_bus.write32(gp1_port, 0x10000000U) != MemoryAccess::success ||
        info_bus.read32(gp0_port, gpu_info_value) != MemoryAccess::success ||
        gpu_info_value != 0U)
        return fail(__LINE__);

    // End-to-end: DMA2 linked-list delivers a GP0 fill packet to the GPU sink.
    PsxGpu dma_gpu{};
    PsxBus bus{&dma_gpu};
    constexpr std::uint32_t node = 0x00003000U;
    constexpr std::uint32_t dma_madr = 0x1F8010A0U;
    constexpr std::uint32_t dma_chcr = 0x1F8010A8U;
    constexpr std::uint32_t dpcr = 0x1F8010F0U;
    if (bus.write32(node, (3U << 24U) | 0x00FFFFFFU) != MemoryAccess::success ||
        bus.write32(node + 4U, 0x020000FFU) != MemoryAccess::success ||
        bus.write32(node + 8U, (2U << 16U) | 16U) != MemoryAccess::success ||
        bus.write32(node + 12U, (2U << 16U) | 16U) != MemoryAccess::success ||
        bus.write32(dma_madr, node) != MemoryAccess::success ||
        bus.write32(dpcr, 1U << 11U) != MemoryAccess::success ||
        bus.write32(dma_chcr, 0x01000401U) != MemoryAccess::success)
        return fail(__LINE__);
    bus.advance_cpu_cycles(32U); // Allow the linked-list node and GPU command processing to drain.
    return dma_gpu.vram().read_pixel(16U, 2U) == 31U &&
        dma_gpu.vram().read_pixel(31U, 3U) == 31U &&
        dma_gpu.vram().read_pixel(48U, 2U) == 0U;
}
