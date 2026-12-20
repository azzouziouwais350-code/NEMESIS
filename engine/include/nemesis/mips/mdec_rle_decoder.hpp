#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nemesis::mips {

enum class MdecRleDecodeStatus : std::uint8_t {
    complete,
    input_exhausted
};

struct MdecRleDecodeResult {
    MdecRleDecodeStatus status{MdecRleDecodeStatus::input_exhausted};
    std::size_t consumed_halfwords{};
};

// Decodes one PS1 MDEC 8x8 coefficient block. Input is a stream of 16-bit
// MDEC words (the caller splits DMA words into little-endian halfwords).
// This stage performs RLE expansion and dequantization, not the IDCT.
class MdecRleDecoder final {
public:
    static constexpr std::uint16_t end_of_block = 0xFE00U;

    [[nodiscard]] static constexpr auto zigzag() noexcept
        -> const std::array<std::uint8_t, 64U>& {
        return zigzag_order_;
    }

    [[nodiscard]] static auto decode_block(
        std::span<const std::uint16_t> input,
        const std::array<std::uint8_t, 64U>& quantization,
        std::array<std::int16_t, 64U>& coefficients) noexcept
        -> MdecRleDecodeResult {
        coefficients.fill(0);
        std::size_t cursor = 0U;

        // DMA transfers are word aligned; FE00 may pad the gap between blocks.
        while (cursor < input.size() && input[cursor] == end_of_block) ++cursor;
        if (cursor == input.size()) {
            return {MdecRleDecodeStatus::input_exhausted, cursor};
        }

        const auto first = input[cursor++];
        const auto q_scale = static_cast<std::uint32_t>((first >> 10U) & 0x3FU);
        std::size_t coefficient_index = 0U;
        std::int32_t value = signed10(first) *
            static_cast<std::int32_t>(quantization[0]);

        for (;;) {
            if (q_scale == 0U) {
                value = signed10(input[cursor - 1U]) * 2;
            }
            value = clamp_signed_11(value);
            const auto destination = q_scale == 0U
                ? coefficient_index
                : static_cast<std::size_t>(zigzag_order_[coefficient_index]);
            coefficients[destination] = static_cast<std::int16_t>(value);

            // The final coefficient fully defines a block; an EOB is optional.
            if (coefficient_index == 63U) {
                return {MdecRleDecodeStatus::complete, cursor};
            }
            if (cursor >= input.size()) {
                return {MdecRleDecodeStatus::input_exhausted, cursor};
            }

            const auto run_level = input[cursor++];
            if (run_level == end_of_block) {
                return {MdecRleDecodeStatus::complete, cursor};
            }

            coefficient_index +=
                static_cast<std::size_t>((run_level >> 10U) & 0x3FU) + 1U;
            if (coefficient_index > 63U) {
                return {MdecRleDecodeStatus::complete, cursor};
            }

            const auto ac = signed10(run_level);
            if (q_scale == 0U) {
                value = ac * 2;
            } else {
                const auto product = ac *
                    static_cast<std::int32_t>(quantization[coefficient_index]) *
                    static_cast<std::int32_t>(q_scale);
                // Match the documented MDEC +4 rounding before division by 8.
                value = (product + 4) / 8;
            }
        }
    }

private:
    [[nodiscard]] static constexpr auto signed10(std::uint16_t value) noexcept
        -> std::int32_t {
        const auto raw = static_cast<std::int32_t>(value & 0x03FFU);
        return (raw & 0x0200) != 0 ? raw - 0x0400 : raw;
    }

    [[nodiscard]] static constexpr auto clamp_signed_11(std::int32_t value) noexcept
        -> std::int32_t {
        return value < -1024 ? -1024 : (value > 1023 ? 1023 : value);
    }

    inline static constexpr std::array<std::uint8_t, 64U> zigzag_order_{
        0U, 1U, 5U, 6U, 14U, 15U, 27U, 28U,
        2U, 4U, 7U, 13U, 16U, 26U, 29U, 42U,
        3U, 8U, 12U, 17U, 25U, 30U, 41U, 43U,
        9U, 11U, 18U, 24U, 31U, 40U, 44U, 53U,
        10U, 19U, 23U, 32U, 39U, 45U, 52U, 54U,
        20U, 22U, 33U, 38U, 46U, 51U, 55U, 60U,
        21U, 34U, 37U, 47U, 50U, 56U, 59U, 61U,
        35U, 36U, 48U, 49U, 57U, 58U, 62U, 63U
    };
};

} // namespace nemesis::mips
