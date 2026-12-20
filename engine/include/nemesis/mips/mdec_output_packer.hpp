#pragma once

#include <nemesis/mips/mdec_color_converter.hpp>

#include <array>
#include <cstdint>

namespace nemesis::mips {

// Byte/word encodings for the documented MDEC output depths.
// The 4-bit monochrome packing mode is deliberately not exposed until its
// nibble ordering is independently verified.
class MdecOutputPacker final {
public:
    using Rgb24Bytes = std::array<std::uint8_t, 3U>;

    [[nodiscard]] static constexpr auto pack_rgb15(
        MdecColorConverter::RgbPixel pixel,
        bool bit15) noexcept -> std::uint16_t {
        return static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(pixel.red >> 3U) & 0x1FU) |
            ((static_cast<std::uint16_t>(pixel.green >> 3U) & 0x1FU) << 5U) |
            ((static_cast<std::uint16_t>(pixel.blue >> 3U) & 0x1FU) << 10U) |
            (bit15 ? 0x8000U : 0U));
    }

    [[nodiscard]] static constexpr auto pack_rgb24(
        MdecColorConverter::RgbPixel pixel) noexcept -> Rgb24Bytes {
        return {pixel.red, pixel.green, pixel.blue};
    }

    [[nodiscard]] static constexpr auto pack_monochrome8(
        std::uint8_t sample) noexcept -> std::uint8_t {
        return sample;
    }
};

} // namespace nemesis::mips
