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

    // Reverb enable controls writes to the reflection stage. The filter reads
    // and wet output continue while disabled, matching the documented SPU
    // behavior. Input samples are already selected by the voice/CD send logic.
    [[nodiscard]] auto process(
        std::int16_t input_left, std::int16_t input_right,
        bool enabled = true) noexcept -> SpuReverbSample {
        const auto left_in = multiply_q15(input_left, volume(v_l_in));
        const auto right_in = multiply_q15(input_right, volume(v_r_in));

        if (enabled) {
            const auto left_previous = read_previous_relative(m_l_same);
            const auto right_previous = read_previous_relative(m_r_same);
            const auto left_reflection = left_in +
                multiply_q15(read_relative(d_l_same), volume(v_wall)) -
                left_previous;
            const auto right_reflection = right_in +
                multiply_q15(read_relative(d_r_same), volume(v_wall)) -
                right_previous;
            write_relative(m_l_same, iir_result(left_reflection, left_previous));
            write_relative(m_r_same, iir_result(right_reflection, right_previous));

            const auto left_cross_previous = read_previous_relative(m_l_diff);
            const auto right_cross_previous = read_previous_relative(m_r_diff);
            const auto left_cross = left_in +
                multiply_q15(read_relative(d_r_diff), volume(v_wall)) -
                left_cross_previous;
            const auto right_cross = right_in +
                multiply_q15(read_relative(d_l_diff), volume(v_wall)) -
                right_cross_previous;
            write_relative(m_l_diff, iir_result(left_cross, left_cross_previous));
            write_relative(m_r_diff, iir_result(right_cross, right_cross_previous));
        }

        auto left = comb_sum(m_l_comb1, m_l_comb2, m_l_comb3, m_l_comb4);
        auto right = comb_sum(m_r_comb1, m_r_comb2, m_r_comb3, m_r_comb4);
        left = all_pass(left, m_l_apf1, d_apf1, v_apf1, enabled);
        right = all_pass(right, m_r_apf1, d_apf1, v_apf1, enabled);
        left = all_pass(left, m_l_apf2, d_apf2, v_apf2, enabled);
        right = all_pass(right, m_r_apf2, d_apf2, v_apf2, enabled);

        const SpuReverbSample result{
            saturate(multiply_q15(left, static_cast<std::int16_t>(output_left_volume_))),
            saturate(multiply_q15(right, static_cast<std::int16_t>(output_right_volume_)))
        };
        advance();
        return result;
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

    [[nodiscard]] static auto multiply_q15(std::int32_t sample, std::int32_t volume) noexcept
        -> std::int32_t {
        // SPU fixed-point products use a signed arithmetic shift. In C++20,
        // right-shifting a negative signed integer rounds toward negative
        // infinity; division by 32768 would instead truncate toward zero.
        const auto product = static_cast<std::int64_t>(sample) * volume;
        return static_cast<std::int32_t>(product >> 15U);
    }

    [[nodiscard]] static auto saturate(std::int32_t value) noexcept -> std::int16_t {
        return static_cast<std::int16_t>(std::clamp(value, -32768, 32767));
    }

    [[nodiscard]] auto address_for(std::size_t index, std::int32_t extra = 0) const noexcept
        -> std::uint32_t {
        const auto displacement = static_cast<std::int32_t>(
            static_cast<std::int16_t>(registers_[index])) + extra;
        const auto absolute = static_cast<std::int64_t>(current_address_) +
            static_cast<std::int64_t>(displacement) * 8;
        const auto wrapped = static_cast<std::uint32_t>(absolute) & ram_end;
        return std::max(work_area_start_, wrapped);
    }

    [[nodiscard]] auto read_relative(std::size_t index) const noexcept -> std::int32_t {
        return static_cast<std::int16_t>(ram_.read_spu16(address_for(index)));
    }

    [[nodiscard]] auto read_previous_relative(std::size_t index) const noexcept
        -> std::int32_t {
        const auto address = address_for(index);
        const auto previous = std::max(work_area_start_,
            static_cast<std::uint32_t>(static_cast<std::int64_t>(address) - 2) & ram_end);
        return static_cast<std::int16_t>(ram_.read_spu16(previous));
    }

    [[nodiscard]] auto iir_result(std::int32_t reflection, std::int32_t previous) const noexcept
        -> std::int16_t {
        const auto coefficient = volume(v_iir);
        const auto filtered = multiply_q15(reflection, coefficient) + previous;
        // The SPU has a documented special case for VIIR=-8000h: the
        // final stored reflection value is negated.
        return saturate(coefficient == -32768 ? -filtered : filtered);
    }

    auto write_relative(std::size_t index, std::int16_t value) noexcept -> void {
        ram_.write_spu16(address_for(index), static_cast<std::uint16_t>(value));
    }

    [[nodiscard]] auto comb_sum(
        std::size_t first, std::size_t second,
        std::size_t third, std::size_t fourth) const noexcept -> std::int32_t {
        return multiply_q15(read_relative(first), volume(v_comb1)) +
            multiply_q15(read_relative(second), volume(v_comb2)) +
            multiply_q15(read_relative(third), volume(v_comb3)) +
            multiply_q15(read_relative(fourth), volume(v_comb4));
    }

    [[nodiscard]] auto all_pass(
        std::int32_t input, std::size_t address_register,
        std::size_t displacement_register, std::size_t volume_register,
        bool write_enabled) noexcept
        -> std::int32_t {
        const auto delayed = static_cast<std::int32_t>(static_cast<std::int16_t>(
            ram_.read_spu16(address_for(address_register,
                -static_cast<std::int16_t>(registers_[displacement_register])))));
        const auto filtered = input - multiply_q15(delayed, volume(volume_register));
        if (write_enabled) write_relative(address_register, saturate(filtered));
        return multiply_q15(filtered, volume(volume_register)) + delayed;
    }

    auto advance() noexcept -> void {
        current_address_ = std::max(work_area_start_,
            (current_address_ + 2U) & ram_end);
    }

    SpuRam& ram_;
    std::array<std::uint16_t, register_count> registers_{};
    std::uint32_t work_area_start_{};
    std::uint32_t current_address_{};
    std::uint16_t output_left_volume_{};
    std::uint16_t output_right_volume_{};
};

} // namespace nemesis::mips
