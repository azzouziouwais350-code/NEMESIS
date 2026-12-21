#pragma once

#include <nemesis/mips/mdec_color_converter.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// Reconstructs one colored 16x16 MDEC macroblock from Cr, Cb and Y1..Y4.
// The hardware-visible output is exposed as four independently addressable
// 8x8 RGB blocks; the conversion coefficients remain provisional.
class MdecMacroblockAssembler final {
public:
    using Block = std::array<std::int32_t, 64U>;
    using ColoredPixels = std::array<MdecColorConverter::RgbPixel, 256U>;
    using ColoredBlockPixels = std::array<MdecColorConverter::RgbPixel, 64U>;
    using MonochromePixels = std::array<std::uint8_t, 64U>;

    struct ColoredBlocks {
        Block cr{};
        Block cb{};
        Block y1{};
        Block y2{};
        Block y3{};
        Block y4{};
    };

    // MDEC output blocks are 8x8 pixels. The block index follows the
    // status-register convention: 0=Y1, 1=Y2, 2=Y3, 3=Y4.
    // Returns false for an invalid index instead of silently selecting a block.
    [[nodiscard]] static constexpr auto assemble_colored_block(
        const ColoredBlocks& blocks,
        std::uint8_t block_index,
        bool signed_output,
        ColoredBlockPixels& output) noexcept -> bool {
        output = {};
        if (block_index >= 4U) return false;

        const Block* luminance = &blocks.y1;
        if (block_index == 1U) luminance = &blocks.y2;
        else if (block_index == 2U) luminance = &blocks.y3;
        else if (block_index == 3U) luminance = &blocks.y4;

        for (std::size_t y = 0U; y < 8U; ++y) {
            for (std::size_t x = 0U; x < 8U; ++x) {
                const auto sample_index = x + y * 8U;
                const auto chroma_index = (x / 2U) + (y / 2U) * 8U;
                output[sample_index] = MdecColorConverter::convert_yuv(
                    (*luminance)[sample_index],
                    blocks.cr[chroma_index],
                    blocks.cb[chroma_index],
                    signed_output);
            }
        }
        return true;
    }

    [[nodiscard]] static constexpr auto assemble_colored(
        const ColoredBlocks& blocks,
        bool signed_output) noexcept -> ColoredPixels {
        ColoredPixels output{};
        for (std::uint8_t block = 0U; block < 4U; ++block) {
            ColoredBlockPixels block_pixels{};
            (void)assemble_colored_block(
                blocks, block, signed_output, block_pixels);
            const auto origin_x = (block & 1U) != 0U ? 8U : 0U;
            const auto origin_y = (block & 2U) != 0U ? 8U : 0U;
            for (std::size_t y = 0U; y < 8U; ++y) {
                for (std::size_t x = 0U; x < 8U; ++x) {
                    output[(origin_x + x) + (origin_y + y) * 16U] =
                        block_pixels[x + y * 8U];
                }
            }
        }
        return output;
    }

    [[nodiscard]] static constexpr auto convert_monochrome(
        const Block& luminance,
        bool signed_output) noexcept -> MonochromePixels {
        MonochromePixels output{};
        for (std::size_t i = 0U; i < luminance.size(); ++i)
            output[i] = MdecColorConverter::convert_monochrome(
                luminance[i], signed_output);
        return output;
    }
};

} // namespace nemesis::mips
