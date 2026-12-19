#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <nemesis/mips/spu_reverb.hpp>

namespace nemesis::mips {

// 44.1 kHz <-> 22.05 kHz conversion used at the SPU reverb boundary.
// The coefficient table and phase schedule follow the publicly documented
// 39-tap PS1 resampling filter. This class owns only rate conversion; the
// caller supplies the reverb tick so MMIO enable semantics stay in the device.
class SpuReverbResampler final {
public:
    static constexpr std::size_t tap_count = 39U;

    template <typename ReverbTick>
    [[nodiscard]] auto process(
        std::int16_t input_left, std::int16_t input_right,
        ReverbTick&& reverb_tick) noexcept -> SpuReverbSample {
        downsample_[0][position_] = input_left;
        downsample_[0][position_ + 64U] = input_left;
        downsample_[1][position_] = input_right;
        downsample_[1][position_ + 64U] = input_right;

        std::int32_t output_left = 0;
        std::int32_t output_right = 0;
        if ((position_ & 1U) != 0U) {
            const auto left_input = downsample_channel(0U);
            const auto right_input = downsample_channel(1U);
            const auto wet = std::forward<ReverbTick>(reverb_tick)(
                left_input, right_input);

            upsample_[0][position_ >> 1U] = wet.left;
            upsample_[0][(position_ >> 1U) + 32U] = wet.left;
            upsample_[0][(position_ >> 1U) + 64U] = wet.left;
            upsample_[1][position_ >> 1U] = wet.right;
            upsample_[1][(position_ >> 1U) + 32U] = wet.right;
            upsample_[1][(position_ >> 1U) + 64U] = wet.right;

            output_left = upsample_channel(0U);
            output_right = upsample_channel(1U);
        } else {
            const auto index = (((position_ >> 1U) - 19U) & 0x1FU) + 9U;
            output_left = upsample_[0][index];
            output_right = upsample_[1][index];
        }

        position_ = (position_ + 1U) & 0x3FU;
        return {
            clamp16(output_left),
            clamp16(output_right)
        };
    }

    auto reset() noexcept -> void {
        for (auto& channel : downsample_) channel.fill(0);
        for (auto& channel : upsample_) channel.fill(0);
        position_ = 0U;
    }

    [[nodiscard]] auto position() const noexcept -> std::size_t {
        return position_;
    }

private:
    static constexpr std::array<std::int16_t, tap_count> coefficients_{
        -0x0001, 0x0000, 0x0002, 0x0000, -0x000A, 0x0000, 0x0023, 0x0000,
        -0x0067, 0x0000, 0x010A, 0x0000, -0x0268, 0x0000, 0x0534, 0x0000,
        -0x0B90, 0x0000, 0x2806, 0x4000, 0x2806, 0x0000, -0x0B90, 0x0000,
        0x0534, 0x0000, -0x0268, 0x0000, 0x010A, 0x0000, -0x0067, 0x0000,
        0x0023, 0x0000, -0x000A, 0x0000, 0x0002, 0x0000, -0x0001
    };

    [[nodiscard]] auto downsample_channel(std::size_t channel) const noexcept
        -> std::int16_t {
        const auto start = (position_ - 38U) & 0x3FU;
        std::int64_t accumulator = 0;
        for (std::size_t tap = 0U; tap < tap_count; ++tap) {
            accumulator += static_cast<std::int32_t>(coefficients_[tap]) *
                downsample_[channel][start + tap];
        }
        return clamp16(static_cast<std::int32_t>(accumulator >> 15U));
    }

    [[nodiscard]] auto upsample_channel(std::size_t channel) const noexcept
        -> std::int32_t {
        const auto start = ((position_ >> 1U) - 19U) & 0x1FU;
        std::int64_t accumulator = 0;
        for (std::size_t tap = 0U; tap < tap_count; ++tap) {
            accumulator += static_cast<std::int32_t>(coefficients_[tap]) *
                upsample_[channel][start + tap];
        }
        return static_cast<std::int32_t>(accumulator >> 14U);
    }

    [[nodiscard]] static auto clamp16(std::int32_t value) noexcept
        -> std::int16_t {
        return static_cast<std::int16_t>(std::clamp(value, -32768, 32767));
    }

    std::array<std::array<std::int16_t, 128>, 2> downsample_{};
    std::array<std::array<std::int16_t, 96>, 2> upsample_{};
    std::size_t position_{};
};

} // namespace nemesis::mips
