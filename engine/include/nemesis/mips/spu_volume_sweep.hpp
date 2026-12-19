#pragma once

#include <algorithm>
#include <cstdint>

namespace nemesis::mips {

// Per-channel SPU volume generator. The sweep clock is the 44.1 kHz output
// sample clock. Timing follows the documented PS1 shift/step accumulator;
// unusual high-shift hardware quirks remain subject to hardware validation.
class SpuVolumeSweep final {
public:
    [[nodiscard]] auto tick(std::uint16_t register_value) noexcept -> std::int32_t {
        if (!initialized_ || register_value != register_value_) {
            configure(register_value);
        }
        if (!sweep_enabled_) return current_level_;
        advance();
        return current_level_;
    }

    auto reset() noexcept -> void {
        register_value_ = 0U;
        current_level_ = 0;
        counter_ = 0U;
        shift_ = 0U;
        step_ = 0U;
        exponential_ = false;
        decreasing_ = false;
        negative_phase_ = false;
        sweep_enabled_ = false;
        initialized_ = false;
    }

    [[nodiscard]] auto level() const noexcept -> std::int32_t {
        return current_level_;
    }

private:
    static constexpr std::int32_t maximum_level = 32767;
    static constexpr std::int32_t minimum_level = -32768;

    [[nodiscard]] static auto decode_direct(std::uint16_t value) noexcept
        -> std::int32_t {
        auto level = static_cast<std::int32_t>(value & 0x7FFFU);
        if ((level & 0x4000) != 0) level -= 0x8000;
        return level * 2;
    }

    auto configure(std::uint16_t value) noexcept -> void {
        register_value_ = value;
        initialized_ = true;
        counter_ = 0U;
        sweep_enabled_ = (value & 0x8000U) != 0U;
        if (!sweep_enabled_) {
            current_level_ = decode_direct(value);
            return;
        }

        exponential_ = (value & 0x4000U) != 0U;
        decreasing_ = (value & 0x2000U) != 0U;
        negative_phase_ = (value & 0x1000U) != 0U;
        shift_ = static_cast<std::uint8_t>((value >> 2U) & 0x1FU);
        step_ = static_cast<std::uint8_t>(value & 0x03U);
    }

    auto advance() noexcept -> void {
        // Rate 0x7F is a documented special case: no step and no saturation.
        if (shift_ == 0x1FU && step_ == 0x03U) return;

        std::int32_t delta = 7 - static_cast<std::int32_t>(step_);
        if (decreasing_ != negative_phase_) delta = ~delta;
        const auto step_shift = shift_ < 11U ? 11U - shift_ : 0U;
        delta *= static_cast<std::int32_t>(1U << step_shift);

        std::uint32_t counter_increment = 0x8000U;
        if (shift_ > 11U) {
            const auto counter_shift = static_cast<unsigned>(shift_ - 11U);
            counter_increment = counter_shift >= 16U
                ? 0U : (counter_increment >> counter_shift);
        }

        if (exponential_ && !decreasing_ && current_level_ > 0x6000) {
            if (shift_ < 10U) {
                delta /= 4;
            } else if (shift_ >= 11U) {
                counter_increment /= 4U;
            } else {
                delta /= 4;
                counter_increment /= 4U;
            }
        } else if (exponential_ && decreasing_) {
            delta = (delta * current_level_) / 0x8000;
        }

        counter_increment = std::max(counter_increment, 1U);
        counter_ += counter_increment;
        if ((counter_ & 0x8000U) == 0U) return;
        counter_ &= 0x7FFFU;

        current_level_ += delta;
        if (!decreasing_) {
            current_level_ = std::clamp(current_level_, minimum_level, maximum_level);
        } else if (negative_phase_) {
            current_level_ = std::clamp(current_level_, minimum_level, 0);
        } else {
            current_level_ = std::max(current_level_, 0);
        }
    }

    std::uint16_t register_value_{};
    std::int32_t current_level_{};
    std::uint32_t counter_{};
    std::uint8_t shift_{};
    std::uint8_t step_{};
    bool exponential_{};
    bool decreasing_{};
    bool negative_phase_{};
    bool sweep_enabled_{};
    bool initialized_{};
};

} // namespace nemesis::mips
