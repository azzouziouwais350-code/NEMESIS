#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nemesis::mips {

enum class SpuAdpcmDecodeStatus : std::uint8_t {
    success,
    unsupported_filter
};

struct SpuAdpcmBlock {
    static constexpr std::size_t sample_count = 28U;
    std::array<std::int16_t, sample_count> samples{};
    std::uint8_t shift{};
    std::uint8_t filter{};
    std::uint8_t flags{};
    SpuAdpcmDecodeStatus status{SpuAdpcmDecodeStatus::unsupported_filter};

    [[nodiscard]] auto loop_end() const noexcept -> bool { return (flags & 0x01U) != 0U; }
    [[nodiscard]] auto loop_repeat() const noexcept -> bool { return (flags & 0x02U) != 0U; }
    [[nodiscard]] auto loop_start() const noexcept -> bool { return (flags & 0x04U) != 0U; }
};

class SpuAdpcmDecoder final {
public:
    [[nodiscard]] auto decode(std::span<const std::uint8_t, 16U> bytes) noexcept
        -> const SpuAdpcmBlock& {
        output_ = {};
        const auto header = bytes[0U];
        const auto filter = static_cast<std::uint8_t>((header >> 4U) & 0x0FU);
        if (filter >= positive_coefficients.size()) {
            output_.status = SpuAdpcmDecodeStatus::unsupported_filter;
            return output_;
        }

        const auto encoded_shift = static_cast<std::uint8_t>(header & 0x0FU);
        const auto shift = static_cast<std::uint8_t>(
            encoded_shift >= 13U ? 9U : encoded_shift);
        output_.shift = shift;
        output_.filter = filter;
        output_.flags = bytes[1U];

        for (std::size_t i = 0U; i < SpuAdpcmBlock::sample_count; ++i) {
            const auto packed = bytes[2U + i / 2U];
            const auto nibble = static_cast<std::int32_t>(
                (packed >> ((i & 1U) * 4U)) & 0x0FU);
            const auto signed_nibble = nibble >= 8 ? nibble - 16 : nibble;
            const auto residual = arithmetic_shift_right(signed_nibble * 4096, shift);
            const auto prediction = arithmetic_shift_right(
                previous_ * positive_coefficients[filter] +
                older_ * negative_coefficients[filter] + 32, 6U);
            const auto sample = std::clamp(residual + prediction, -32768, 32767);
            output_.samples[i] = static_cast<std::int16_t>(sample);
            older_ = previous_;
            previous_ = sample;
        }

        output_.status = SpuAdpcmDecodeStatus::success;
        return output_;
    }

    auto reset() noexcept -> void {
        previous_ = 0;
        older_ = 0;
        output_ = {};
    }

    [[nodiscard]] auto previous_sample() const noexcept -> std::int32_t { return previous_; }
    [[nodiscard]] auto older_sample() const noexcept -> std::int32_t { return older_; }
    [[nodiscard]] auto output() const noexcept -> const SpuAdpcmBlock& { return output_; }

private:
    static constexpr std::array<std::int32_t, 5U> positive_coefficients{
        {0, 60, 115, 98, 122}};
    static constexpr std::array<std::int32_t, 5U> negative_coefficients{
        {0, 0, -52, -55, -60}};

    [[nodiscard]] static constexpr auto arithmetic_shift_right(
        std::int32_t value, unsigned shift) noexcept -> std::int32_t {
        if (shift == 0U) return value;
        const auto divisor = static_cast<std::uint32_t>(1U) << shift;
        if (value >= 0) return value / static_cast<std::int32_t>(divisor);
        const auto magnitude = static_cast<std::uint32_t>(-value);
        return -static_cast<std::int32_t>((magnitude + divisor - 1U) / divisor);
    }

    std::int32_t previous_{};
    std::int32_t older_{};
    SpuAdpcmBlock output_{};
};

} // namespace nemesis::mips
