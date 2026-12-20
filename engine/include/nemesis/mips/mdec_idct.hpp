#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace nemesis::mips {

// Two-pass matrix IDCT using the programmable MDEC(3) scale table.
//
// The fixed-point rounding follows the published PSX-SPX approximation:
// scale / 8, then (sum + 0x0FFF) / 0x2000 on each pass. The reference notes
// that this is not a bit-exact hardware description; callers must not treat
// this implementation as cycle- or pixel-accurate.
class MdecIdct final {
public:
    using Coefficients = std::array<std::int16_t, 64U>;
    using ScaleTable = std::array<std::int16_t, 64U>;
    using Samples = std::array<std::int32_t, 64U>;

    static constexpr std::int64_t rounding_bias = 0x0FFF;
    static constexpr std::int64_t fractional_divisor = 0x2000;

    static auto transform(
        const Coefficients& coefficients,
        const ScaleTable& scale_table,
        Samples& samples) noexcept -> void {
        std::array<std::int32_t, 64U> source{};
        std::array<std::int32_t, 64U> destination{};
        for (std::size_t i = 0U; i < coefficients.size(); ++i)
            source[i] = coefficients[i];

        for (std::size_t pass = 0U; pass < 2U; ++pass) {
            for (std::size_t x = 0U; x < 8U; ++x) {
                for (std::size_t y = 0U; y < 8U; ++y) {
                    std::int64_t sum = 0;
                    for (std::size_t z = 0U; z < 8U; ++z) {
                        const auto source_index = y + z * 8U;
                        const auto scale_index = x + z * 8U;
                        // The hardware/reference matrix uses the upper 13 bits.
                        const auto scale = static_cast<std::int32_t>(
                            scale_table[scale_index]) >> 3U;
                        sum += static_cast<std::int64_t>(source[source_index]) *
                            scale;
                    }
                    const auto rounded =
                        (sum + rounding_bias) / fractional_divisor;
                    destination[x + y * 8U] =
                        static_cast<std::int32_t>(rounded);
                }
            }
            source.swap(destination);
        }

        samples = source;
    }
};

} // namespace nemesis::mips
