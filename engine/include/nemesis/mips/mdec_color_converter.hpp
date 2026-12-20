#pragma once

#include <cstdint>

namespace nemesis::mips {

// MDEC post-IDCT sample conversion. The fixed-point coefficients are rounded
// Q16 approximations of the published decimal YUV matrix; PSX-SPX notes that
// the physical chip's exact fixed-point precision is unknown.
class MdecColorConverter final {
public:
    struct RgbPixel {
        std::uint8_t red{};
        std::uint8_t green{};
        std::uint8_t blue{};
    };

    [[nodiscard]] static constexpr auto convert_yuv(
        std::int32_t y,
        std::int32_t cr,
        std::int32_t cb,
        bool signed_output) noexcept -> RgbPixel {
        constexpr std::int64_t q16 = 1LL << 16U;
        constexpr std::int64_t red_cr = 91881;       // 1.402 * 65536
        constexpr std::int64_t green_cb = -22525;    // -0.3437 * 65536
        constexpr std::int64_t green_cr = -46812;    // -0.7143 * 65536
        constexpr std::int64_t blue_cb = 116130;     // 1.772 * 65536

        const auto r = clamp_signed_byte(y + round_q16(red_cr * cr));
        const auto g = clamp_signed_byte(
            y + round_q16(green_cb * cb + green_cr * cr));
        const auto b = clamp_signed_byte(y + round_q16(blue_cb * cb));
        const auto bias = signed_output ? 0 : 128;
        return {
            static_cast<std::uint8_t>(r + bias),
            static_cast<std::uint8_t>(g + bias),
            static_cast<std::uint8_t>(b + bias)
        };
    }

    [[nodiscard]] static constexpr auto convert_monochrome(
        std::int32_t y,
        bool signed_output) noexcept -> std::uint8_t {
        // Hardware first wraps/clips to signed 9-bit, then saturates to s8.
        const auto raw = static_cast<std::uint32_t>(y) & 0x1FFU;
        const auto signed_y = (raw & 0x100U) != 0U
            ? static_cast<std::int32_t>(raw) - 0x200
            : static_cast<std::int32_t>(raw);
        const auto clipped = clamp_signed_byte(signed_y);
        return static_cast<std::uint8_t>(clipped + (signed_output ? 0 : 128));
    }

private:
    [[nodiscard]] static constexpr auto round_q16(
        std::int64_t value) noexcept -> std::int32_t {
        constexpr std::int64_t half = 1LL << 15U;
        constexpr std::int64_t unit = 1LL << 16U;
        return static_cast<std::int32_t>(
            value >= 0 ? (value + half) / unit : (value - half) / unit);
    }

    [[nodiscard]] static constexpr auto clamp_signed_byte(
        std::int32_t value) noexcept -> std::int32_t {
        return value < -128 ? -128 : (value > 127 ? 127 : value);
    }
};

} // namespace nemesis::mips
