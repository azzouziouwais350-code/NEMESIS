#pragma once

#include <cstdint>
#include <limits>

namespace nemesis::mips {

// Counts periodic raster-domain events using an explicitly calibrated
// rational period. One event occurs every period_numerator / period_denominator
// input time units. The initial phase is explicit; no NTSC/PAL defaults exist.
// This accumulator counts edges only. It does not assign edge timestamps or
// identify HBlank/VBlank semantics.
class RationalPhaseAccumulator final {
public:
    constexpr RationalPhaseAccumulator(
        std::uint64_t period_numerator,
        std::uint64_t period_denominator,
        std::uint64_t initial_phase_numerator = 0U) noexcept
        : period_numerator_(period_numerator),
          period_denominator_(period_denominator),
          phase_numerator_(initial_phase_numerator) {}

    [[nodiscard]] constexpr auto valid() const noexcept -> bool {
        return period_numerator_ != 0U && period_denominator_ != 0U &&
            phase_numerator_ < period_numerator_;
    }

    [[nodiscard]] constexpr auto phase_numerator() const noexcept
        -> std::uint64_t {
        return phase_numerator_;
    }

    [[nodiscard]] constexpr auto period_numerator() const noexcept
        -> std::uint64_t {
        return period_numerator_;
    }

    [[nodiscard]] constexpr auto period_denominator() const noexcept
        -> std::uint64_t {
        return period_denominator_;
    }

    // Advances by input time units and returns the number of crossed edges.
    // State and output remain unchanged on invalid configuration or overflow.
    [[nodiscard]] auto advance(
        std::uint64_t elapsed_units,
        std::uint64_t& edge_count) noexcept -> bool {
        if (!valid()) return false;
        if (elapsed_units >
            (std::numeric_limits<std::uint64_t>::max() -
             phase_numerator_) / period_denominator_)
            return false;

        const auto accumulated = phase_numerator_ +
            elapsed_units * period_denominator_;
        const auto next_count = accumulated / period_numerator_;
        const auto next_phase = accumulated % period_numerator_;
        phase_numerator_ = next_phase;
        edge_count = next_count;
        return true;
    }

    auto reset(std::uint64_t initial_phase_numerator = 0U) noexcept -> bool {
        if (period_numerator_ == 0U || period_denominator_ == 0U ||
            initial_phase_numerator >= period_numerator_)
            return false;
        phase_numerator_ = initial_phase_numerator;
        return true;
    }

private:
    std::uint64_t period_numerator_{};
    std::uint64_t period_denominator_{};
    std::uint64_t phase_numerator_{};
};

} // namespace nemesis::mips
