#pragma once

#include <nemesis/mips/mdec_color_converter.hpp>

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// Byte/word encodings for the documented MDEC output depths.
// Four-bit monochrome packing is implemented below; nibble ordering is
// emulator-cross-checked but not yet verified against physical hardware.
class MdecOutputPacker final {
public:
    using Rgb24Bytes = std::array<std::uint8_t, 3U>;

private:
    [[nodiscard]] static constexpr auto to_five_bits(
        std::uint8_t component) noexcept -> std::uint16_t {
        const auto rounded = (static_cast<std::uint16_t>(component) + 4U) >> 3U;
        return static_cast<std::uint16_t>(rounded > 31U ? 31U : rounded);
    }

public:
    [[nodiscard]] static constexpr auto pack_rgb15(
        MdecColorConverter::RgbPixel pixel,
        bool bit15) noexcept -> std::uint16_t {
        return static_cast<std::uint16_t>(
            to_five_bits(pixel.red) |
            (static_cast<std::uint16_t>(to_five_bits(pixel.green)) << 5U) |
            (static_cast<std::uint16_t>(to_five_bits(pixel.blue)) << 10U) |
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

    // Eight 4-bit grayscale pixels are packed low-nibble first into one word.
    // The sample's high nibble is retained, matching the documented 4bpp
    // luminance reduction. Ordering is emulator-cross-checked, not hardware-verified.
    [[nodiscard]] static constexpr auto pack_monochrome4(
        const std::array<std::uint8_t, 8U>& samples) noexcept -> std::uint32_t {
        std::uint32_t packed = 0U;
        for (std::size_t i = 0U; i < samples.size(); ++i)
            packed |= static_cast<std::uint32_t>(samples[i] >> 4U) <<
                (i * 4U);
        return packed;
    }
};

} // namespace nemesis::mips
