#pragma once

#include <nemesis/mips/mdec_color_converter.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// Reconstructs one colored 16x16 MDEC macroblock from Cr, Cb and Y1..Y4.
// Chroma is shared by each 2x2 group of luminance pixels, as documented for
// the PS1 MDEC. The conversion coefficients remain provisional.
class MdecMacroblockAssembler final {
public:
    using Block = std::array<std::int32_t, 64U>;
    using ColoredPixels = std::array<MdecColorConverter::RgbPixel, 256U>;
    using MonochromePixels = std::array<std::uint8_t, 64U>;

    struct ColoredBlocks {
        Block cr{};
        Block cb{};
        Block y1{};
        Block y2{};
        Block y3{};
        Block y4{};
    };

    [[nodiscard]] static constexpr auto assemble_colored(
        const ColoredBlocks& blocks,
        bool signed_output) noexcept -> ColoredPixels {
        ColoredPixels output{};
        for (std::size_t y = 0U; y < 16U; ++y) {
            for (std::size_t x = 0U; x < 16U; ++x) {
                const auto local_x = x & 7U;
                const auto local_y = y & 7U;
                const auto block_index = (y >= 8U ? 2U : 0U) +
                    (x >= 8U ? 1U : 0U);
                const auto sample_index = local_x + local_y * 8U;
                const Block* luminance = &blocks.y1;
                if (block_index == 1U) luminance = &blocks.y2;
                else if (block_index == 2U) luminance = &blocks.y3;
                else if (block_index == 3U) luminance = &blocks.y4;

                const auto chroma_index = (x / 2U) + (y / 2U) * 8U;
                output[x + y * 16U] = MdecColorConverter::convert_yuv(
                    (*luminance)[sample_index],
                    blocks.cr[chroma_index],
                    blocks.cb[chroma_index],
                    signed_output);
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
