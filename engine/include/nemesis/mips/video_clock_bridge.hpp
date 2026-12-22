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

} // namespace nemesis::mips
