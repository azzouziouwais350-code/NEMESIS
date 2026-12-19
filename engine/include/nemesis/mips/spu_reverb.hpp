#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include <nemesis/mips/spu_ram.hpp>

namespace nemesis::mips {

struct SpuReverbSample {
    std::int16_t left{};
    std::int16_t right{};
};

// Sample-level model of the PS1 SPU's stereo reverb work area and filter
// network. The caller must schedule one process() call per 22.05 kHz reverb
// tick; host/device timing and the 39-tap rate-conversion filter are separate.
class SpuReverb final {
public:
    static constexpr std::size_t register_count = 32U;
    static constexpr std::uint32_t ram_end = 0x7FFFEU;

    enum Register : std::size_t {
        d_apf1, d_apf2, v_iir, v_comb1, v_comb2, v_comb3, v_comb4, v_wall,
        v_apf1, v_apf2, m_l_same, m_r_same, m_l_comb1, m_r_comb1,
        m_l_comb2, m_r_comb2, d_l_same, d_r_same, m_l_diff, m_r_diff,
        m_l_comb3, m_r_comb3, m_l_comb4, m_r_comb4, d_l_diff, d_r_diff,
        m_l_apf1, m_r_apf1, m_l_apf2, m_r_apf2, v_l_in, v_r_in
    };

    explicit SpuReverb(SpuRam& ram) noexcept : ram_(ram) {}

    [[nodiscard]] auto read_register(std::size_t index) const noexcept
        -> std::uint16_t {
        return index < registers_.size() ? registers_[index] : 0U;
    }

    auto write_register(std::size_t index, std::uint16_t value) noexcept -> bool {
        if (index >= registers_.size()) return false;
        registers_[index] = value;
        return true;
    }

    auto set_work_area_start(std::uint16_t address_units) noexcept -> void {
        work_area_start_ = (static_cast<std::uint32_t>(address_units) << 3U) & ram_end;
        current_address_ = work_area_start_;
    }

    [[nodiscard]] auto work_area_start() const noexcept -> std::uint16_t {
        return static_cast<std::uint16_t>(work_area_start_ >> 3U);
    }

    [[nodiscard]] auto current_address() const noexcept -> std::uint32_t {
        return current_address_;
    }

    // One invocation represents one 22.05 kHz SPU reverb tick.
    [[nodiscard]] auto process(
        std::int16_t input_left, std::int16_t input_right,
        bool enabled = true) noexcept -> SpuReverbSample {
        const std::array<std::int32_t, 2> input{input_left, input_right};

        if (enabled) {
            for (std::size_t channel = 0U; channel < 2U; ++channel) {
                const auto opposite = channel ^ 1U;
                const auto iir_input_a = saturate(
                    (multiply_shift(read_relative(iir_source_a(channel)), volume(v_wall), 14U) +
                     multiply_shift(input[channel], volume(input_coefficient(channel)), 14U)) >> 1U);
                const auto iir_input_b = saturate(
                    (multiply_shift(read_relative(iir_source_b(opposite)), volume(v_wall), 14U) +
                     multiply_shift(input[channel], volume(input_coefficient(channel)), 14U)) >> 1U);

                const auto previous_a = read_relative(iir_destination_a(channel), -1);
                const auto previous_b = read_relative(iir_destination_b(channel), -1);
                const auto iir_a = saturate(
                    (multiply_shift(iir_input_a, volume(v_iir), 14U) +
                     (iir_accumulator(previous_a) >> 14U)) >> 1U);
                const auto iir_b = saturate(
                    (multiply_shift(iir_input_b, volume(v_iir), 14U) +
                     (iir_accumulator(previous_b) >> 14U)) >> 1U);
                write_relative(iir_destination_a(channel), iir_a);
                write_relative(iir_destination_b(channel), iir_b);
            }
        }

        std::array<std::int32_t, 2> output{};
        for (std::size_t channel = 0U; channel < 2U; ++channel) {
            const auto acc =
                multiply_shift(read_relative(comb_source_a(channel)), volume(v_comb1), 14U) +
                multiply_shift(read_relative(comb_source_b(channel)), volume(v_comb2), 14U) +
                multiply_shift(read_relative(comb_source_c(channel)), volume(v_comb3), 14U) +
                multiply_shift(read_relative(comb_source_d(channel)), volume(v_comb4), 14U);

            const auto fb_a = read_relative(mix_destination_a(channel),
                -static_cast<std::int32_t>(registers_[d_apf1]) * 4);
            const auto fb_b = read_relative(mix_destination_b(channel),
                -static_cast<std::int32_t>(registers_[d_apf2]) * 4);
            const auto mda = saturate(
                (acc + multiply_shift(fb_a, negate_saturated(volume(v_apf1)), 14U)) >> 1U);
            const auto mdb = saturate(fb_a +
                ((multiply_shift(mda, volume(v_apf1), 14U) +
                  multiply_shift(fb_b, negate_saturated(volume(v_apf2)), 14U)) >> 1U));
            output[channel] = saturate(fb_b +
                multiply_shift(mdb, volume(v_apf2), 15U));

            if (enabled) {
                write_relative(mix_destination_a(channel), static_cast<std::int16_t>(mda));
                write_relative(mix_destination_b(channel), static_cast<std::int16_t>(mdb));
            }
        }

        const SpuReverbSample result{
            saturate(output[0]),
            saturate(output[1])
        };
        advance();
        return result;
    }

    [[nodiscard]] auto apply_output_volume(SpuReverbSample sample) const noexcept
        -> SpuReverbSample {
        return {
            saturate(multiply_shift(sample.left,
                static_cast<std::int16_t>(output_left_volume_), 15U)),
            saturate(multiply_shift(sample.right,
                static_cast<std::int16_t>(output_right_volume_), 15U))
        };
    }
    auto set_output_volumes(std::uint16_t left, std::uint16_t right) noexcept -> void {
        output_left_volume_ = left;
        output_right_volume_ = right;
    }

    [[nodiscard]] auto output_left_volume() const noexcept -> std::uint16_t {
        return output_left_volume_;
    }
    [[nodiscard]] auto output_right_volume() const noexcept -> std::uint16_t {
        return output_right_volume_;
    }

    auto reset() noexcept -> void {
        registers_.fill(0U);
        work_area_start_ = 0U;
        current_address_ = 0U;
        output_left_volume_ = 0U;
        output_right_volume_ = 0U;
    }

private:
    [[nodiscard]] auto volume(std::size_t index) const noexcept -> std::int32_t {
        return static_cast<std::int16_t>(registers_[index]);
    }

    [[nodiscard]] static auto multiply_shift(
        std::int32_t sample, std::int32_t coefficient, unsigned shift) noexcept
        -> std::int32_t {
        const auto product = static_cast<std::int64_t>(sample) * coefficient;
        return static_cast<std::int32_t>(product >> shift);
    }

    [[nodiscard]] static auto saturate(std::int32_t value) noexcept -> std::int16_t {
        return static_cast<std::int16_t>(std::clamp(value, -32768, 32767));
    }

    [[nodiscard]] static auto negate_saturated(std::int32_t value) noexcept
        -> std::int32_t {
        return value == -32768 ? 32767 : -value;
    }

    // Register offsets are in 8-byte units; the cursor is in halfwords.
    [[nodiscard]] auto address_for(
        std::size_t index, std::int32_t extra_halfwords = 0) const noexcept
        -> std::uint32_t {
        static constexpr std::uint32_t halfword_mask = ram_end / 2U;
        const auto displacement = static_cast<std::uint32_t>(registers_[index]);
        const auto relative = static_cast<std::uint32_t>(
            static_cast<std::int64_t>(displacement) * 4 + extra_halfwords) &
            halfword_mask;
        auto offset = current_address_ / 2U + relative;
        if ((offset & (halfword_mask + 1U)) != 0U)
            offset += work_area_start_ / 2U;
        return (offset & halfword_mask) * 2U;
    }

    [[nodiscard]] auto read_relative(
        std::size_t index, std::int32_t extra_halfwords = 0) const noexcept
        -> std::int32_t {
        return static_cast<std::int16_t>(ram_.read_spu16(
            address_for(index, extra_halfwords)));
    }

    auto write_relative(std::size_t index, std::int16_t value) noexcept -> void {
        ram_.write_spu16(address_for(index), static_cast<std::uint16_t>(value));
    }

    [[nodiscard]] auto iir_accumulator(std::int32_t sample) const noexcept
        -> std::int32_t {
        const auto alpha = volume(v_iir);
        if (alpha == -32768)
            return sample == -32768 ? 0 : sample * -65536;
        return sample * (32768 - alpha);
    }

    [[nodiscard]] static constexpr auto iir_source_a(std::size_t c) noexcept -> std::size_t {
        return c == 0U ? d_l_same : d_r_same;
    }
    [[nodiscard]] static constexpr auto iir_source_b(std::size_t c) noexcept -> std::size_t {
        return c == 0U ? d_l_diff : d_r_diff;
    }
    [[nodiscard]] static constexpr auto iir_destination_a(std::size_t c) noexcept -> std::size_t {
        return c == 0U ? m_l_same : m_r_same;
    }
    [[nodiscard]] static constexpr auto iir_destination_b(std::size_t c) noexcept -> std::size_t {
        return c == 0U ? m_l_diff : m_r_diff;
    }
    [[nodiscard]] static constexpr auto comb_source_a(std::size_t c) noexcept -> std::size_t {
        return c == 0U ? m_l_comb1 : m_r_comb1;
    }
    [[nodiscard]] static constexpr auto comb_source_b(std::size_t c) noexcept -> std::size_t {
        return c == 0U ? m_l_comb2 : m_r_comb2;
    }
    [[nodiscard]] static constexpr auto comb_source_c(std::size_t c) noexcept -> std::size_t {
        return c == 0U ? m_l_comb3 : m_r_comb3;
    }
    [[nodiscard]] static constexpr auto comb_source_d(std::size_t c) noexcept -> std::size_t {
        return c == 0U ? m_l_comb4 : m_r_comb4;
    }
    [[nodiscard]] static constexpr auto mix_destination_a(std::size_t c) noexcept -> std::size_t {
        return c == 0U ? m_l_apf1 : m_r_apf1;
    }
    [[nodiscard]] static constexpr auto mix_destination_b(std::size_t c) noexcept -> std::size_t {
        return c == 0U ? m_l_apf2 : m_r_apf2;
    }
    [[nodiscard]] static constexpr auto input_coefficient(std::size_t c) noexcept -> std::size_t {
        return c == 0U ? v_l_in : v_r_in;
    }

    auto advance() noexcept -> void {
        current_address_ = (current_address_ + 2U) & ram_end;
        if (current_address_ == 0U)
            current_address_ = work_area_start_;
    }

    SpuRam& ram_;
    std::array<std::uint16_t, register_count> registers_{};
    std::uint32_t work_area_start_{};
    std::uint32_t current_address_{};
    std::uint16_t output_left_volume_{};
    std::uint16_t output_right_volume_{};
};

} // namespace nemesis::mips
