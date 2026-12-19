#pragma once

#include <algorithm>
#include <cstdint>

namespace nemesis::mips {

enum class SpuAdsrPhase : std::uint8_t {
    off,
    attack,
    decay,
    sustain,
    release
};

// Deterministic ADSR envelope clocked once per 44.1 kHz SPU output tick.
// Implements the documented shift/step accumulator model; hardware timing
// edge cases and empirical quirks remain subject to reference validation.
class SpuAdsrEnvelope final {
public:
    auto start(std::uint16_t adsr1, std::uint16_t adsr2) noexcept -> void {
        adsr1_ = adsr1;
        adsr2_ = adsr2;
        level_ = 0;
        counter_ = 0U;
        phase_ = SpuAdsrPhase::attack;
    }

    auto key_off() noexcept -> void {
        if (phase_ != SpuAdsrPhase::off) {
            phase_ = SpuAdsrPhase::release;
            counter_ = 0U;
        }
    }

    auto tick() noexcept -> std::uint16_t {
        if (phase_ == SpuAdsrPhase::off) return envelope();

        Rate rate{};
        bool increasing = false;
        bool exponential = false;
        switch (phase_) {
        case SpuAdsrPhase::attack:
            increasing = true;
            exponential = (adsr1_ & 0x8000U) != 0U;
            rate.shift = static_cast<std::uint8_t>((adsr1_ >> 10U) & 0x1FU);
            rate.step = static_cast<std::uint8_t>((adsr1_ >> 8U) & 0x03U);
            break;
        case SpuAdsrPhase::decay:
            if (level_ <= sustain_level()) {
                level_ = sustain_level();
                phase_ = SpuAdsrPhase::sustain;
                counter_ = 0U;
                return envelope();
            }
            rate.shift = static_cast<std::uint8_t>((adsr1_ >> 4U) & 0x0FU);
            rate.step = 0U;
            exponential = true;
            break;
        case SpuAdsrPhase::sustain:
            increasing = (adsr2_ & 0x4000U) == 0U;
            exponential = (adsr2_ & 0x8000U) != 0U;
            rate.shift = static_cast<std::uint8_t>((adsr2_ >> 8U) & 0x1FU);
            rate.step = static_cast<std::uint8_t>((adsr2_ >> 6U) & 0x03U);
            break;
        case SpuAdsrPhase::release:
            rate.shift = static_cast<std::uint8_t>(adsr2_ & 0x1FU);
            rate.step = 0U;
            exponential = (adsr2_ & 0x0020U) != 0U;
            break;
        case SpuAdsrPhase::off:
            return envelope();
        }

        auto step = static_cast<std::int32_t>(7 - rate.step);
        if (!increasing) step = ~step;
        step *= static_cast<std::int32_t>(1U << (rate.shift < 11U ? 11U - rate.shift : 0U));
        auto increment = static_cast<std::uint32_t>(0x8000U >>
            (rate.shift > 11U ? rate.shift - 11U : 0U));

        if (exponential && increasing && level_ > 0x6000) {
            if (rate.shift < 10U) {
                step /= 4;
            } else if (rate.shift >= 11U) {
                increment /= 4U;
            } else {
                step /= 2;
                increment /= 2U;
            }
        } else if (exponential && !increasing) {
            step = (step * level_) / 0x8000;
        }

        increment = std::max(increment, 1U);
        counter_ += increment;
        if (counter_ < 0x8000U) return envelope();
        counter_ -= 0x8000U;

        const auto next = level_ + step;
        if (increasing) {
            level_ = std::min(next, 0x7FFF);
        } else {
            level_ = std::max(next, 0);
        }

        if (phase_ == SpuAdsrPhase::attack && level_ == 0x7FFF) {
            phase_ = SpuAdsrPhase::decay;
            counter_ = 0U;
        } else if (phase_ == SpuAdsrPhase::decay && level_ <= sustain_level()) {
            level_ = sustain_level();
            phase_ = SpuAdsrPhase::sustain;
            counter_ = 0U;
        } else if (phase_ == SpuAdsrPhase::release && level_ == 0) {
            phase_ = SpuAdsrPhase::off;
            counter_ = 0U;
        }
        return envelope();
    }

    [[nodiscard]] auto envelope() const noexcept -> std::uint16_t {
        return static_cast<std::uint16_t>(level_);
    }
    [[nodiscard]] auto phase() const noexcept -> SpuAdsrPhase { return phase_; }

    auto set_envelope(std::uint16_t value) noexcept -> void {
        level_ = value <= 0x7FFFU
            ? static_cast<std::int32_t>(value)
            : static_cast<std::int32_t>(value) - 0x10000;
    }

    auto reset() noexcept -> void {
        adsr1_ = 0U;
        adsr2_ = 0U;
        level_ = 0;
        counter_ = 0U;
        phase_ = SpuAdsrPhase::off;
    }

private:
    struct Rate {
        std::uint8_t shift{};
        std::uint8_t step{};
    };

    [[nodiscard]] auto sustain_level() const noexcept -> std::int32_t {
        return std::min<std::int32_t>(
            (static_cast<std::int32_t>(adsr1_ & 0x0FU) + 1) * 0x800, 0x7FFF);
    }

    std::uint16_t adsr1_{};
    std::uint16_t adsr2_{};
    std::int32_t level_{};
    std::uint32_t counter_{};
    SpuAdsrPhase phase_{SpuAdsrPhase::off};
};

} // namespace nemesis::mips
