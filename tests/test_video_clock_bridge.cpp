#include <nemesis/mips/video_clock_bridge.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>

auto test_video_clock_bridge() -> bool {
    using nemesis::mips::PsxVideoClockBridge;
    using nemesis::mips::PsxVideoRegion;

    const auto fail = [](int line) noexcept {
        std::fprintf(stderr, "[FAIL] video clock bridge assertion at line %d\n", line);
        return false;
    };

    PsxVideoClockBridge ntsc{PsxVideoRegion::ntsc};
    PsxVideoClockBridge pal{PsxVideoRegion::pal};
    std::uint64_t output = 0U;

    if (ntsc.video_clock_hz() != 53'693'175U ||
        pal.video_clock_hz() != 53'203'425U ||
        !ntsc.advance_cpu_cycles(PsxVideoClockBridge::cpu_clock_hz, output) ||
        output != PsxVideoClockBridge::ntsc_video_clock_hz ||
        ntsc.phase_numerator() != 0U ||
        !pal.advance_cpu_cycles(PsxVideoClockBridge::cpu_clock_hz, output) ||
        output != PsxVideoClockBridge::pal_video_clock_hz ||
        pal.phase_numerator() != 0U)
        return fail(__LINE__);

    // Arbitrary chunking must produce exactly the same oscillator count and
    // residual rational phase as one large advancement.
    constexpr std::uint64_t total_cpu_cycles = 12'345'678U;
    PsxVideoClockBridge ntsc_batched{PsxVideoRegion::ntsc};
    PsxVideoClockBridge ntsc_split{PsxVideoRegion::ntsc};
    std::uint64_t batched_video_cycles = 0U;
    std::uint64_t split_video_cycles = 0U;
    if (!ntsc_batched.advance_cpu_cycles(total_cpu_cycles,
            batched_video_cycles))
        return fail(__LINE__);

    constexpr std::uint64_t chunks[]{
        1U, 7U, 31U, 1'024U, 65'537U, 2'000'003U, 10'279'075U};
    std::uint64_t consumed = 0U;
    for (const auto chunk : chunks) {
        if (!ntsc_split.advance_cpu_cycles(chunk, output) ||
            split_video_cycles >
                std::numeric_limits<std::uint64_t>::max() - output)
            return fail(__LINE__);
        split_video_cycles += output;
        consumed += chunk;
    }
    if (consumed != total_cpu_cycles ||
        split_video_cycles != batched_video_cycles ||
        ntsc_split.phase_numerator() != ntsc_batched.phase_numerator())
        return fail(__LINE__);

    // PAL uses its own exact reduced ratio and is also chunking invariant.
    PsxVideoClockBridge pal_batched{PsxVideoRegion::pal};
    PsxVideoClockBridge pal_split{PsxVideoRegion::pal};
    std::uint64_t pal_batched_cycles = 0U;
    std::uint64_t pal_split_cycles = 0U;
    if (!pal_batched.advance_cpu_cycles(total_cpu_cycles, pal_batched_cycles))
        return fail(__LINE__);
    for (const auto chunk : chunks) {
        if (!pal_split.advance_cpu_cycles(chunk, output) ||
            pal_split_cycles >
                std::numeric_limits<std::uint64_t>::max() - output)
            return fail(__LINE__);
        pal_split_cycles += output;
    }
    if (pal_split_cycles != pal_batched_cycles ||
        pal_split.phase_numerator() != pal_batched.phase_numerator())
        return fail(__LINE__);

    ntsc_split.reset();
    if (ntsc_split.phase_numerator() != 0U ||
        !ntsc_split.advance_cpu_cycles(1U, output) ||
        output != 1U || ntsc_split.phase_numerator() !=
            PsxVideoClockBridge::ntsc_numerator -
                PsxVideoClockBridge::denominator)
        return fail(__LINE__);

    // A one-cycle advancement is exactly represented as an integer output
    // plus a retained negative-free remainder; reset returns to phase zero.
    ntsc_split.reset();
    if (ntsc_split.phase_numerator() != 0U) return fail(__LINE__);

    return true;
}
