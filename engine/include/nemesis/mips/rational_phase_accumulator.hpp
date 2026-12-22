#pragma once

#include <cstdint>
#include <limits>
#include <type_traits>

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

 
// Exact position of a periodic edge on an integer-tick timeline. The
// fractional component is numerator / denominator of one master tick.
struct RationalRasterEdge final {
    std::uint64_t tick{};
    std::uint64_t fractional_numerator{};
    std::uint64_t denominator{};
};

// Emits periodic raster-domain edges with rational sub-tick positions.
// The period and starting phase are explicit; this class deliberately has no
// NTSC/PAL profile and does not assign HBlank/VBlank meaning to an edge.
class RationalRasterEventSource final {
public:
    constexpr RationalRasterEventSource(
        std::uint64_t period_numerator,
        std::uint64_t period_denominator,
        std::uint64_t initial_phase_numerator = 0U,
        std::uint64_t initial_tick = 0U) noexcept
        : phase_(period_numerator, period_denominator,
                 initial_phase_numerator),
          now_tick_(initial_tick) {}

    [[nodiscard]] constexpr auto valid() const noexcept -> bool {
        return phase_.valid();
    }

    [[nodiscard]] constexpr auto now_tick() const noexcept
        -> std::uint64_t {
        return now_tick_;
    }

    [[nodiscard]] constexpr auto phase_numerator() const noexcept
        -> std::uint64_t {
        return phase_.phase_numerator();
    }

    // Emits all edges in (now_tick, now_tick + elapsed_ticks], expressed
    // exactly as integer tick plus a rational sub-tick fraction. Arithmetic
    // and slice bounds are validated before the first callback.
    template <typename Callback>
    [[nodiscard]] auto advance_ticks(
        std::uint64_t elapsed_ticks,
        Callback&& callback) noexcept -> bool {
        static_assert(std::is_nothrow_invocable_v<Callback&, RationalRasterEdge>,
            "RationalRasterEventSource callbacks must be noexcept");
        if (!valid() ||
            elapsed_ticks >
                std::numeric_limits<std::uint64_t>::max() - now_tick_)
            return false;

        auto next_phase = phase_;
        std::uint64_t edge_count = 0U;
        if (!next_phase.advance(elapsed_ticks, edge_count))
            return false;

        if (edge_count != 0U) {
            const auto first_distance =
                phase_.period_numerator() - phase_.phase_numerator();
            const auto last_index = edge_count - 1U;
            if (last_index != 0U &&
                last_index >
                    (std::numeric_limits<std::uint64_t>::max() -
                     first_distance) / phase_.period_numerator())
                return false;
            const auto last_distance = first_distance +
                last_index * phase_.period_numerator();
            const auto last_whole_ticks =
                last_distance / phase_.period_denominator();
            if (last_whole_ticks > elapsed_ticks)
                return false;
            if (last_whole_ticks >
                std::numeric_limits<std::uint64_t>::max() - now_tick_)
                return false;
        }

        const auto start_tick = now_tick_;
        const auto denominator = phase_.period_denominator();
        const auto period = phase_.period_numerator();
        const auto first_distance = edge_count == 0U ? 0U :
            period - phase_.phase_numerator();

        phase_ = next_phase;
        now_tick_ += elapsed_ticks;

        for (std::uint64_t index = 0U; index < edge_count; ++index) {
            const auto distance = first_distance + index * period;
            callback(RationalRasterEdge{
                start_tick + distance / denominator,
                distance % denominator,
                denominator});
        }
        return true;
    }

    auto reset(
        std::uint64_t initial_phase_numerator = 0U,
        std::uint64_t initial_tick = 0U) noexcept -> bool {
        if (!phase_.reset(initial_phase_numerator)) return false;
        now_tick_ = initial_tick;
        return true;
    }

private:
    RationalPhaseAccumulator phase_;
    std::uint64_t now_tick_{};
};

} // namespace nemesis::mips
