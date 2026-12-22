#pragma once

#include <cstdint>
#include <limits>

namespace nemesis::mips {

// Nominal PS1 oscillator ratios relative to the 33.8688 MHz R3000A clock.
// The ratios are reduced integers; phase is retained across calls so callers
// may advance the machine in arbitrary CPU-cycle chunks without drift.
enum class PsxVideoRegion : std::uint8_t {
    ntsc,
    pal,
};

class PsxVideoClockBridge final {
public:
    static constexpr std::uint64_t cpu_clock_hz = 33'868'800U;
    static constexpr std::uint64_t ntsc_video_clock_hz = 53'693'175U;
    static constexpr std::uint64_t pal_video_clock_hz = 53'203'425U;
    static constexpr std::uint64_t ntsc_numerator = 715'909U;
    static constexpr std::uint64_t pal_numerator = 709'379U;
    static constexpr std::uint64_t denominator = 451'584U;

    explicit constexpr PsxVideoClockBridge(
        PsxVideoRegion region = PsxVideoRegion::ntsc) noexcept
        : region_(region) {}

    [[nodiscard]] constexpr auto region() const noexcept -> PsxVideoRegion {
        return region_;
    }

    [[nodiscard]] constexpr auto phase_numerator() const noexcept
        -> std::uint64_t {
        return phase_numerator_;
    }

    [[nodiscard]] constexpr auto video_clock_hz() const noexcept
        -> std::uint64_t {
        return region_ == PsxVideoRegion::ntsc
            ? ntsc_video_clock_hz : pal_video_clock_hz;
    }

    // Converts elapsed CPU cycles to whole video-oscillator cycles.
    // The output and internal phase are unchanged if arithmetic cannot be
    // represented. No scanline, blanking edge, or dot-clock event is inferred.
    [[nodiscard]] auto advance_cpu_cycles(
        std::uint64_t cpu_cycles,
        std::uint64_t& video_cycles) noexcept -> bool {
        const auto numerator = region_ == PsxVideoRegion::ntsc
            ? ntsc_numerator : pal_numerator;
        const auto whole = cpu_cycles / denominator;
        const auto remainder = cpu_cycles % denominator;

        if (whole > std::numeric_limits<std::uint64_t>::max() / numerator)
            return false;

        const auto whole_video_cycles = whole * numerator;
        const auto fractional_total =
            remainder * numerator + phase_numerator_;
        const auto fractional_video_cycles = fractional_total / denominator;
        const auto next_phase = fractional_total % denominator;

        if (whole_video_cycles >
            std::numeric_limits<std::uint64_t>::max() -
                fractional_video_cycles)
            return false;

        const auto result = whole_video_cycles + fractional_video_cycles;
        phase_numerator_ = next_phase;
        video_cycles = result;
        return true;
    }

    auto reset() noexcept -> void {
        phase_numerator_ = 0U;
    }

private:
    PsxVideoRegion region_{PsxVideoRegion::ntsc};
    std::uint64_t phase_numerator_{};
};


// Converts the physical GPU oscillator into dot-clock pulses for one fixed
// display divider. The divider is explicit because it comes from GP1(08h);
// HBlank/VBlank edges and raster positions are deliberately outside this class.
class PsxGpuDotClock final {
public:
    explicit constexpr PsxGpuDotClock(
        PsxVideoRegion region,
        std::uint8_t divider) noexcept
        : bridge_(region), divider_(divider) {}

    [[nodiscard]] static constexpr auto valid_divider(
        std::uint8_t divider) noexcept -> bool {
        return divider == 4U || divider == 5U || divider == 7U ||
            divider == 8U || divider == 10U;
    }

    [[nodiscard]] constexpr auto divider() const noexcept -> std::uint8_t {
        return divider_;
    }

    [[nodiscard]] constexpr auto video_phase() const noexcept
        -> std::uint8_t {
        return video_phase_;
    }

    [[nodiscard]] constexpr auto oscillator_phase() const noexcept
        -> std::uint64_t {
        return bridge_.phase_numerator();
    }

    // Advances the independent GPU oscillator and returns complete dot-clock
    // pulses. The CPU/GPU frequency ratio and divider remainder both survive
    // arbitrary call boundaries. This returns pulse counts, not edge timestamps.
    [[nodiscard]] auto advance_cpu_cycles(
        std::uint64_t cpu_cycles,
        std::uint64_t& dot_pulses) noexcept -> bool {
        if (!valid_divider(divider_)) return false;

        auto next_bridge = bridge_;
        std::uint64_t video_cycles = 0U;
        if (!next_bridge.advance_cpu_cycles(cpu_cycles, video_cycles))
            return false;

        const auto whole_dots = video_cycles / divider_;
        const auto fractional_video_cycles =
            video_phase_ + (video_cycles % divider_);
        const auto extra_dots = fractional_video_cycles / divider_;
        if (whole_dots >
            std::numeric_limits<std::uint64_t>::max() - extra_dots)
            return false;

        const auto result = whole_dots + extra_dots;
        bridge_ = next_bridge;
        video_phase_ = static_cast<std::uint8_t>(
            fractional_video_cycles % divider_);
        dot_pulses = result;
        return true;
    }

    auto reset() noexcept -> void {
        bridge_.reset();
        video_phase_ = 0U;
    }

private:
    PsxVideoClockBridge bridge_;
    std::uint8_t divider_{};
    std::uint8_t video_phase_{};
};


// A shared integer timebase for CPU and GPU events. One master tick is the
// reduced-ratio numerator unit: a CPU cycle is 715909 ticks (NTSC) or 709379
// ticks (PAL), while one GPU oscillator cycle is exactly 451584 ticks.
// The origin is a deterministic model phase, not a measured hardware reset phase.
struct PsxMasterTimeSlice final {
    std::uint64_t begin_tick{};
    std::uint64_t end_tick{};
    std::uint64_t dot_edge_count{};
    std::uint64_t first_dot_edge_tick{};
    std::uint64_t last_dot_edge_tick{};
    std::uint64_t dot_period_ticks{};
    std::uint64_t cpu_cycle_ticks{};
};

// A timestamp group may contain a CPU boundary, a GPU dot edge, or both.
// Coincident clocks are deliberately grouped; this type does not impose
// hardware ordering between simultaneous CPU and GPU actions.
struct PsxMasterTimeEvent final {
    std::uint64_t master_tick{};
    bool cpu_cycle_boundary{};
    bool dot_clock_edge{};
};

class PsxMasterTimebase final {
public:
    static constexpr std::uint64_t video_cycle_ticks = 451'584U;
    static constexpr std::uint64_t ntsc_cpu_cycle_ticks = 715'909U;
    static constexpr std::uint64_t pal_cpu_cycle_ticks = 709'379U;

    explicit constexpr PsxMasterTimebase(
        PsxVideoRegion region,
        std::uint8_t dot_divider) noexcept
        : region_(region), dot_divider_(dot_divider) {}

    [[nodiscard]] constexpr auto region() const noexcept -> PsxVideoRegion {
        return region_;
    }

    [[nodiscard]] constexpr auto dot_divider() const noexcept -> std::uint8_t {
        return dot_divider_;
    }

    [[nodiscard]] constexpr auto valid() const noexcept -> bool {
        return (region_ == PsxVideoRegion::ntsc ||
                region_ == PsxVideoRegion::pal) &&
            PsxGpuDotClock::valid_divider(dot_divider_);
    }

    [[nodiscard]] constexpr auto now_ticks() const noexcept -> std::uint64_t {
        return now_ticks_;
    }

    [[nodiscard]] constexpr auto cpu_cycle_ticks() const noexcept
        -> std::uint64_t {
        return region_ == PsxVideoRegion::ntsc
            ? ntsc_cpu_cycle_ticks : pal_cpu_cycle_ticks;
    }

    [[nodiscard]] constexpr auto dot_period_ticks() const noexcept
        -> std::uint64_t {
        return video_cycle_ticks * dot_divider_;
    }

    // Advances the common timeline by whole CPU cycles and reports every
    // dot-clock edge in the interval (begin_tick, end_tick]. First/last edge
    // timestamps plus count preserve exact ordering without allocating an
    // event for every dot. A scheduler can enumerate intermediate edges.
    [[nodiscard]] auto advance_cpu_cycles(
        std::uint64_t cpu_cycles,
        PsxMasterTimeSlice& output) noexcept -> bool {
        if (!valid()) return false;
        const auto ticks_per_cpu_cycle = cpu_cycle_ticks();
        if (cpu_cycles >
            std::numeric_limits<std::uint64_t>::max() / ticks_per_cpu_cycle)
            return false;
        const auto delta_ticks = cpu_cycles * ticks_per_cpu_cycle;
        if (delta_ticks >
            std::numeric_limits<std::uint64_t>::max() - now_ticks_)
            return false;

        PsxMasterTimeSlice slice{};
        slice.begin_tick = now_ticks_;
        slice.end_tick = now_ticks_ + delta_ticks;
        slice.cpu_cycle_ticks = ticks_per_cpu_cycle;

        const auto period = dot_period_ticks();
        slice.dot_period_ticks = period;
        const auto completed_periods = slice.begin_tick / period;
        if (completed_periods <
            std::numeric_limits<std::uint64_t>::max() / period) {
            const auto first_edge = (completed_periods + 1U) * period;
            if (first_edge <= slice.end_tick) {
                slice.first_dot_edge_tick = first_edge;
                slice.dot_edge_count =
                    (slice.end_tick - first_edge) / period + 1U;
                slice.last_dot_edge_tick = first_edge +
                    (slice.dot_edge_count - 1U) * period;
            }
        }

        now_ticks_ = slice.end_tick;
        output = slice;
        return true;
    }

    // Visits each dot-clock edge in the supplied slice in chronological
    // order. The slice is validated before the first callback, so malformed
    // or foreign slices cannot cause partial event delivery.
    template <typename Callback>
    [[nodiscard]] auto for_each_dot_edge(
        const PsxMasterTimeSlice& slice,
        Callback&& callback) const noexcept -> bool {
        if (!valid() || slice.begin_tick > slice.end_tick ||
            slice.dot_period_ticks != dot_period_ticks())
            return false;
        if (slice.dot_edge_count == 0U)
            return slice.first_dot_edge_tick == 0U &&
                slice.last_dot_edge_tick == 0U;
        if (slice.first_dot_edge_tick <= slice.begin_tick ||
            slice.first_dot_edge_tick > slice.end_tick ||
            slice.last_dot_edge_tick < slice.first_dot_edge_tick ||
            (slice.last_dot_edge_tick - slice.first_dot_edge_tick) %
                slice.dot_period_ticks != 0U)
            return false;
        const auto first_period = slice.begin_tick / slice.dot_period_ticks;
        if (first_period >=
                std::numeric_limits<std::uint64_t>::max() /
                    slice.dot_period_ticks ||
            slice.first_dot_edge_tick !=
                (first_period + 1U) * slice.dot_period_ticks)
            return false;
        const auto expected_count =
            (slice.end_tick - slice.first_dot_edge_tick) /
                slice.dot_period_ticks + 1U;
        if (expected_count != slice.dot_edge_count ||
            slice.first_dot_edge_tick +
                (slice.dot_edge_count - 1U) * slice.dot_period_ticks !=
                    slice.last_dot_edge_tick)
            return false;

        auto edge_tick = slice.first_dot_edge_tick;
        for (std::uint64_t index = 0U;
             index < slice.dot_edge_count; ++index) {
            if (!callback(edge_tick)) return false;
            if (index + 1U < slice.dot_edge_count)
                edge_tick += slice.dot_period_ticks;
        }
        return true;
    }

    // Merges CPU-cycle boundaries and GPU dot edges in chronological
    // order. Simultaneous events are reported as one group so the machine
    // scheduler can apply its separately validated tie-breaking policy.
    template <typename Callback>
    [[nodiscard]] auto for_each_master_event(
        const PsxMasterTimeSlice& slice,
        Callback&& callback) const noexcept -> bool {
        if (!valid() || slice.begin_tick > slice.end_tick ||
            slice.dot_period_ticks != dot_period_ticks() ||
            slice.cpu_cycle_ticks != cpu_cycle_ticks())
            return false;
        const auto elapsed = slice.end_tick - slice.begin_tick;
        if (elapsed % slice.cpu_cycle_ticks != 0U) return false;
        const auto cpu_count = elapsed / slice.cpu_cycle_ticks;

        if (slice.dot_edge_count == 0U) {
            if (slice.first_dot_edge_tick != 0U ||
                slice.last_dot_edge_tick != 0U)
                return false;
        } else {
            if (slice.first_dot_edge_tick <= slice.begin_tick ||
                slice.first_dot_edge_tick > slice.end_tick ||
                slice.last_dot_edge_tick < slice.first_dot_edge_tick ||
                (slice.last_dot_edge_tick - slice.first_dot_edge_tick) %
                    slice.dot_period_ticks != 0U)
                return false;
            const auto first_period =
                slice.begin_tick / slice.dot_period_ticks;
            if (first_period >=
                    std::numeric_limits<std::uint64_t>::max() /
                        slice.dot_period_ticks ||
                slice.first_dot_edge_tick !=
                    (first_period + 1U) * slice.dot_period_ticks)
                return false;
            const auto expected_dot_count =
                (slice.end_tick - slice.first_dot_edge_tick) /
                    slice.dot_period_ticks + 1U;
            if (expected_dot_count != slice.dot_edge_count ||
                slice.first_dot_edge_tick +
                    (slice.dot_edge_count - 1U) * slice.dot_period_ticks !=
                        slice.last_dot_edge_tick)
                return false;
        }

        std::uint64_t cpu_index = 0U;
        std::uint64_t dot_index = 0U;
        while (cpu_index < cpu_count || dot_index < slice.dot_edge_count) {
            const bool has_cpu = cpu_index < cpu_count;
            const bool has_dot = dot_index < slice.dot_edge_count;
            const auto cpu_tick = has_cpu
                ? slice.begin_tick + (cpu_index + 1U) * slice.cpu_cycle_ticks
                : std::numeric_limits<std::uint64_t>::max();
            const auto dot_tick = has_dot
                ? slice.first_dot_edge_tick +
                    dot_index * slice.dot_period_ticks
                : std::numeric_limits<std::uint64_t>::max();
            const auto event_tick = cpu_tick < dot_tick ? cpu_tick : dot_tick;
            const bool cpu_event = has_cpu && cpu_tick == event_tick;
            const bool dot_event = has_dot && dot_tick == event_tick;
            if (!callback(PsxMasterTimeEvent{
                    event_tick, cpu_event, dot_event}))
                return false;
            if (cpu_event) ++cpu_index;
            if (dot_event) ++dot_index;
        }
        return true;
    }

    auto reset() noexcept -> void {
        now_ticks_ = 0U;
    }

private:
    PsxVideoRegion region_{PsxVideoRegion::ntsc};
    std::uint8_t dot_divider_{};
    std::uint64_t now_ticks_{};
};

} // namespace nemesis::mips
