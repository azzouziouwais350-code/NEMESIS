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

} // namespace nemesis::mips
